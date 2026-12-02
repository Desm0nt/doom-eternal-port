// [ETERNAL route B] Roadmap 2.6, first part: the census of "pre-pass only for big occluders" (hle_etr_vkn_prebig.h). Off by default.
// The counters are relaxed atomics (the pre-pass and OPAQUE record on several threads at once); the sampled visibility queue and nothing
// else takes a lock (1 draw in EVERY). The twin table is open addressing over atomics: the pre-pass writes (index address, count) ->
// its classes and frame, OPAQUE reads; a race only loses a census sample.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn_pso.h"
#include "hle_etr_vkn_ctx.h"
#include "hle_etr_vkn_prebig.h"
#include "hle_etr_vkn_tpp.h"   // [5.9 2.12] the classes of pixels a triangle; the draw map (weak)

#define RLX memory_order_relaxed
// the compute cull's pure parts and CPU path (hle_etr_vkn_ncull.c / _ref.cpp; weak: the host test links this file alone)
#pragma weak etr_vkn_ncull_vs_kind
#pragma weak etr_vkn_ncull_vs_rows
#pragma weak etr_vkn_ncull_vs_ek
#pragma weak etr_vkn_ncull_block_rows
#pragma weak etr_vkn_ncull_block
#pragma weak etr_vkn_ncull_kern_classify
#pragma weak etr_vkn_ncull_ref_fetch
#pragma weak etr_vkn_ncull_fmt_code
#pragma weak etr_vkn_ncull_fmt_bytes
#pragma weak etr_vkn_ncull_stride_word
#pragma weak vkn_pso_vk_vertex_format
#pragma weak vkn_pso_decode
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
void *vkn_vis_test_buf(const char *name) __attribute__((weak));
#pragma weak etr_vkn_tpp_level_of   // [5.9 2.12] hle_etr_vkn_tpp.c (DM_VK_NATIVE_TPP=1): a piece's level at the last walk   // dm/gfx/vkn/vkn_vis.c: the CPU mapping of the flag ring (host-visible, coherent)

// ---------------------------------------------------------------- pure
int etr_vkn_prebig_icls(uint32_t n) { return n < 64 ? 0 : n < 256 ? 1 : n < 1024 ? 2 : n < 4096 ? 3 : n < 16384 ? 4 : 5; }
int etr_vkn_prebig_pcls(double px, int near) {
    if (near) return 6;
    return px < 16 ? 0 : px < 64 ? 1 : px < 256 ? 2 : px < 1024 ? 3 : px < 4096 ? 4 : px < 16384 ? 5 : 6;
}
int etr_vkn_prebig_dstate(uint64_t word, int has_depth) {
    if (!has_depth || !vkn_pso_decode) return 0;
    vkn_pso_nvn n; vkn_pso_decode(word, &n);
    if (!n.depth_test) return 0;
    return 1 + (n.depth_write ? 8 : 0) + ((n.depth_func ? n.depth_func - 1 : 0) & 7);
}
int etr_vkn_prebig_role(int ctx) {
    if (ctx == 5 || (ctx >= ETR_CTX_CHUNK0 && ctx < ETR_CTX_CHUNK0 + ETR_PR_KMAX)) return 1;
    if (ctx == 7 || (ctx >= ETR_CTX_CHUNK0 + ETR_PR_KMAX && ctx < ETR_CTX_CHUNK0 + 2 * ETR_PR_KMAX)) return 2;
    return 0;
}
static int clip_edge(const float *in, int n, float *out, int axis, float lim, int keep_ge) {
    int m = 0;
    for (int i = 0; i < n; i++) {
        const float *a = in + 2 * i, *b = in + 2 * ((i + 1) % n);
        const int ia = keep_ge ? a[axis] >= lim : a[axis] <= lim, ib = keep_ge ? b[axis] >= lim : b[axis] <= lim;
        if (ia) { out[2 * m] = a[0]; out[2 * m + 1] = a[1]; m++; }
        if (ia != ib) {
            const float t = (lim - a[axis]) / (b[axis] - a[axis]);
            out[2 * m] = a[0] + t * (b[0] - a[0]); out[2 * m + 1] = a[1] + t * (b[1] - a[1]);
            out[2 * m + axis] = lim; m++;
        }
    }
    return m;
}
double etr_vkn_prebig_clip_area(const float xy[6], const float r[4]) {
    for (int k = 0; k < 6; k++) if (!isfinite(xy[k])) return 0.0;
    float p[2][2 * 9]; int n = 3; memcpy(p[0], xy, 6 * sizeof(float));
    n = clip_edge(p[0], n, p[1], 0, r[0], 1); if (n < 3) return 0.0;
    n = clip_edge(p[1], n, p[0], 0, r[2], 0); if (n < 3) return 0.0;
    n = clip_edge(p[0], n, p[1], 1, r[1], 1); if (n < 3) return 0.0;
    n = clip_edge(p[1], n, p[0], 1, r[3], 0); if (n < 3) return 0.0;
    double s = 0.0;
    for (int i = 0; i < n; i++) { const float *a = p[0] + 2 * i, *b = p[0] + 2 * ((i + 1) % n); s += (double)a[0] * b[1] - (double)b[0] * a[1]; }
    return fabs(s) * 0.5;
}
int etr_vkn_prebig_flag(uint32_t flag, uint32_t stamp) {
    if (flag == stamp) return 1;
    return flag && (int32_t)(flag - stamp) > 0 ? -1 : 0;
}
void etr_vkn_prebig_tri(etr_vkn_pb_meas *m, const float xy[6], int cls, int near, const float rect[4]) {
    m->tris++;
    if (cls == ETR_NC_T_FRUSTUM) return;
    if (near) { m->near++; return; }
    if (cls != ETR_NC_T_VISIBLE) return;   // back / no pixel centre: rasterises nothing
    m->vis++; m->area += etr_vkn_prebig_clip_area(xy, rect);
}

// ---------------------------------------------------------------- state
static int g_on, g_every = 16, g_tris = 64;
enum { LAG = 5, VQ = 16384, TW_BITS = 15, TW_N = 1 << TW_BITS, TW_PROBE = 16, PX_FIX = 16 };
enum { WHY_NOIN, WHY_VS, WHY_INST, WHY_FMT, WHY_STRIDE, WHY_ROWS, WHY_AFFINE, WHY_IDX, WHY_LIST, WHY_N };
static const char *const k_why[WHY_N] = {"no dropped culling GS / indirect", "vertex shader not decompiled", "instanced", "position format", "stride / range", "rows", "affine block", "index past the range", "not a triangle list"};
static const char *const k_ic[ETR_PB_IC] = {"<64", "<256", "<1K", "<4K", "<16K", ">=16K"};
static const char *const k_pc[ETR_PB_PC] = {"<16", "<64", "<256", "<1K", "<4K", "<16K", ">=16K/near", "no data"};
static const char *const k_fn[8] = {"NEVER", "LESS", "EQUAL", "LEQUAL", "GREATER", "NOTEQUAL", "GEQUAL", "ALWAYS"};

typedef _Atomic uint64_t au64;
// pre-pass, every draw
static au64 p_draw[ETR_PB_IC], p_idx[ETR_PB_IC], p_ind, p_donly, p_colour, p_kind[3], p_ds[ETR_PB_DC];
// pre-pass, sampled: by pixel class x index class; indices / pixels (x PX_FIX) by pixel class; why no data; visibility by pixel / index class
static au64 s_n, s_cross[ETR_PB_PC][ETR_PB_IC], s_idx[ETR_PB_PC], s_px[ETR_PB_PC], s_px_ic[ETR_PB_IC], s_why[WHY_N], s_tris, s_near_d;
static au64 v_pc[ETR_PB_PC][3], v_ic[ETR_PB_IC][3], v_lost;   // [0] visible [1] hidden [2] unknown (overwritten / queue full)
// OPAQUE
static au64 o_draw[ETR_PB_DC], o_idx[ETR_PB_DC], o_ind, o_ind_tw, o_tw[ETR_PB_DC][ETR_PB_PC], o_tw_ic[ETR_PB_DC][ETR_PB_IC], o_notw[ETR_PB_DC];
// [5.9 2.12] sampled pre-pass draws with a screen size: triangles by measured pixels a triangle, by level (5 = not in the draw map)
static au64 x_tri[ETR_TPP_LV][ETR_TPP_PC], x_px[ETR_TPP_LV], x_n[ETR_TPP_LV];
static au64 t_full, t_repeat, t_fill, p_frames; static _Atomic uint32_t g_lastf;   // p_frames: frames with pre-pass draws (the "a frame" divisor)
static _Atomic uint64_t tw_key[TW_N]; static _Atomic uint32_t tw_frame[TW_N]; static _Atomic uint8_t tw_ic[TW_N], tw_pc[TW_N];
static _Atomic uint32_t g_cnt[ETR_CTX_REC];
static uint64_t g_tframe; static int g_tframe_on; static const uint32_t *g_tring; static uint32_t g_tring_n;
static pthread_mutex_t g_vmu = PTHREAD_MUTEX_INITIALIZER;
static struct { uint32_t stamp; uint32_t frame; uint8_t ic, pc; } g_vq[VQ];
static uint32_t g_vh, g_vt;   // under g_vmu

#define ADD(a, v) atomic_fetch_add_explicit(&(a), (uint64_t)(v), RLX)
static uint64_t frame_now(void) { return g_tframe_on ? g_tframe : etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0; }
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }

void etr_vkn_prebig_install(void) {
    if (g_on) return;
    g_on = env_int("DM_VK_NATIVE_PREBIG_COUNT", 0) > 0;
    if (!g_on) return;
    g_every = env_int("DM_VK_NATIVE_PREBIG_EVERY", 16); if (g_every < 1) g_every = 1;
    g_tris = env_int("DM_VK_NATIVE_PREBIG_TRIS", 64); if (g_tris < 1) g_tris = 1;
    LOG("[vkn] prebig [2.6 count]: DM_VK_NATIVE_PREBIG_COUNT=1: the census of a \"pre-pass only for big occluders\" policy (nothing drawn changes); "
        "screen size of 1 pre-pass draw in %d (DM_VK_NATIVE_PREBIG_EVERY) from up to %d of its triangles (DM_VK_NATIVE_PREBIG_TRIS); the flag ring %s",
        g_every, g_tris, vkn_vis_test_buf && vkn_vis_test_buf("flag") ? "mapped" : "not made yet (read when it is)");
}
int etr_vkn_prebig_on(void) { return g_on; }
int etr_vkn_prebig_sample(int ctx) {
    if (!g_on || ctx < 0 || ctx >= ETR_CTX_REC) return 0;
    return atomic_fetch_add_explicit(&g_cnt[ctx], 1, RLX) % (uint32_t)g_every == 0;
}

// ---------------------------------------------------------------- the twin table
static uint64_t tw_hash(uint64_t ib, uint32_t count) { uint64_t k = (ib ^ ((uint64_t)count << 40) ^ count) * 0x9e3779b97f4a7c15ull; return k ? k : 1; }
static void tw_put(uint64_t key, int ic, int pc, uint32_t fr) {
    uint32_t h = (uint32_t)(key >> (64 - TW_BITS));
    for (int p = 0; p < TW_PROBE; p++, h = (h + 1) & (TW_N - 1)) {
        uint64_t k = atomic_load_explicit(&tw_key[h], RLX);
        if (!k) { uint64_t z = 0; if (atomic_compare_exchange_strong_explicit(&tw_key[h], &z, key, RLX, RLX)) { ADD(t_fill, 1); k = key; } else k = z; }
        if (k != key) continue;
        if (atomic_exchange_explicit(&tw_frame[h], fr + 1, RLX) == fr + 1) ADD(t_repeat, 1);   // (+1: frame 0 is a frame too)
        atomic_store_explicit(&tw_ic[h], (uint8_t)ic, RLX);
        if (pc != ETR_PB_PNONE) atomic_store_explicit(&tw_pc[h], (uint8_t)(pc + 1), RLX);   // (sticky: the last sampled instance's class)
        return;
    }
    ADD(t_full, 1);
}
static int tw_get(uint64_t key, uint32_t fr, int *ic, int *pc) {
    uint32_t h = (uint32_t)(key >> (64 - TW_BITS));
    for (int p = 0; p < TW_PROBE; p++, h = (h + 1) & (TW_N - 1)) {
        const uint64_t k = atomic_load_explicit(&tw_key[h], RLX);
        if (!k) return 0;
        if (k != key) continue;
        const uint32_t f = atomic_load_explicit(&tw_frame[h], RLX);
        if (!f || (int32_t)(fr + 1 - f) > 3 || (int32_t)(fr + 1 - f) < -3) return 0;   // (a twin of a nearby frame: the contexts record on other threads)
        *ic = atomic_load_explicit(&tw_ic[h], RLX); const int q = atomic_load_explicit(&tw_pc[h], RLX); *pc = q ? q - 1 : ETR_PB_PNONE;
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------- the visibility queue (sampled writer draws)
static void vq_resolve(uint64_t now, int all) {   // under g_vmu
    const uint32_t *ring = g_tring; uint32_t n = g_tring_n;
    if (!ring && vkn_vis_test_buf) { ring = (const uint32_t *)vkn_vis_test_buf("flag"); n = 32768; }   // (VKN_VIS_RING)
    while (g_vt != g_vh) {
        const uint32_t i = g_vt % VQ;
        if (!all && (uint32_t)now - g_vq[i].frame < LAG) break;
        int r = -1;
        if (ring && n) r = etr_vkn_prebig_flag(__atomic_load_n(&ring[g_vq[i].stamp & (n - 1)], __ATOMIC_RELAXED), g_vq[i].stamp);
        const int s = r == 1 ? 0 : r == 0 ? 1 : 2;
        ADD(v_pc[g_vq[i].pc][s], 1); ADD(v_ic[g_vq[i].ic][s], 1);
        g_vt++;
    }
}
static void vq_push(uint32_t stamp, uint64_t now, int ic, int pc) {
    pthread_mutex_lock(&g_vmu);
    vq_resolve(now, 0);
    if (g_vh - g_vt >= VQ) { ADD(v_lost, 1); ADD(v_pc[pc][2], 1); ADD(v_ic[ic][2], 1); }
    else { const uint32_t i = g_vh % VQ; g_vq[i].stamp = stamp; g_vq[i].frame = (uint32_t)now; g_vq[i].ic = (uint8_t)ic; g_vq[i].pc = (uint8_t)pc; g_vh++; }
    pthread_mutex_unlock(&g_vmu);
}

// ---------------------------------------------------------------- the screen size of a sampled draw
static int screen(const etr_vkn_prebig_draw *d, const etr_vkn_ncull_in *in, double *px, int *near) {
    if (!in || !etr_vkn_ncull_vs_kind || !etr_vkn_ncull_kern_classify || !etr_vkn_ncull_block || !etr_vkn_ncull_fmt_code || !vkn_pso_vk_vertex_format) return WHY_NOIN;
    const int kind = etr_vkn_ncull_vs_kind(in->vs_key);
    if (!kind) return WHY_VS;
    if (in->divisor) return WHY_INST;
    if (in->not_list) return WHY_LIST;   // [3.15б fix] a strip / fan: the census reads triangle lists only
    const uint32_t fmt = etr_vkn_ncull_fmt_code(vkn_pso_vk_vertex_format(in->nvn_fmt)), fb = fmt ? etr_vkn_ncull_fmt_bytes(fmt) : 0;
    if (!fmt || !fb || fb > 16) return WHY_FMT;
    const uint32_t sw = etr_vkn_ncull_stride_word(in->stride, in->vb.size, in->attr_offset, fb);
    if (!sw || !in->vb.addr || !in->ib) return WHY_STRIDE;
    if (!in->rows || (int)in->nrows != etr_vkn_ncull_vs_rows(kind, NULL)) return WHY_ROWS;
    float blk[64 * 4]; const int nb = etr_vkn_ncull_block_rows(kind);
    if (nb <= 0 || nb > 64 || etr_vkn_ncull_block(kind, in->rows, blk) != nb) return WHY_AFFINE;
    const int ek = etr_vkn_ncull_vs_ek(kind);
    const uint32_t tris = in->count / 3, nvx = sw >> 8, stride = sw & 255u;
    const uint32_t n = tris < (uint32_t)g_tris ? tris : (uint32_t)g_tris;
    float rect[4] = {0, 0, (float)d->w, (float)d->h};
    if (d->vp[2] > 0 && d->vp[3] != 0) {   // the viewport (a negative height: y flipped) inside the pass
        const float y0 = d->vp[3] > 0 ? d->vp[1] : d->vp[1] + d->vp[3], y1 = d->vp[3] > 0 ? d->vp[1] + d->vp[3] : d->vp[1];
        if (d->vp[0] > rect[0]) rect[0] = d->vp[0];
        if (y0 > rect[1]) rect[1] = y0;
        if (d->vp[0] + d->vp[2] < rect[2]) rect[2] = d->vp[0] + d->vp[2];
        if (y1 < rect[3]) rect[3] = y1;
    }
    etr_vkn_pb_meas m; memset(&m, 0, sizeof m);
    const uint8_t *ix = (const uint8_t *)(uintptr_t)in->ib, *vb = (const uint8_t *)(uintptr_t)(in->vb.addr + in->attr_offset);
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t t = (uint32_t)((uint64_t)k * tris / n);
        float a[3][4]; int v[3];
        for (int j = 0; j < 3; j++) {
            uint32_t x; if (in->isz == 4) memcpy(&x, ix + 4ull * (3ull * t + j), 4); else if (in->isz == 1) x = ix[3ull * t + j]; else { uint16_t s; memcpy(&s, ix + 2ull * (3ull * t + j), 2); x = s; }
            if (x >= nvx) return WHY_IDX;
            uint8_t buf[16]; memset(buf, 0, sizeof buf); memcpy(buf, vb + (uint64_t)x * stride, fb);
            etr_vkn_ncull_ref_fetch(buf, fmt, a[j]); v[j] = (int)x;
        }
        etr_vkn_ncull_dbg dd; const int cls = etr_vkn_ncull_kern_classify(ek, blk, (const float (*)[4])a, v, in->word, 7u, &dd);
        etr_vkn_prebig_tri(&m, dd.xy, cls, ((dd.oc[0] | dd.oc[1] | dd.oc[2]) & 64) != 0, rect);
    }
    ADD(s_tris, n);
    *px = n ? m.area * (double)tris / (double)n : 0.0; *near = m.near != 0;
    return -1;
}

// ---------------------------------------------------------------- the note
void etr_vkn_prebig_note(const etr_vkn_prebig_draw *d, const etr_vkn_ncull_in *in) {
    if (!g_on || !d) return;
    const int role = etr_vkn_prebig_role(d->ctx);
    const uint32_t fr = (uint32_t)frame_now();
    const int ic = etr_vkn_prebig_icls(d->count), ds = etr_vkn_prebig_dstate(d->word, d->has_depth);
    if (role == 1) {
        if (atomic_exchange_explicit(&g_lastf, fr + 1, RLX) != fr + 1) ADD(p_frames, 1);
        if (d->indirect) { ADD(p_ind, 1); return; }
        ADD(p_draw[ic], 1); ADD(p_idx[ic], d->count); ADD(p_ds[ds], 1); ADD(p_kind[d->kind < 3 ? d->kind : 0], 1);
        if (d->nrt) ADD(p_colour, 1); else ADD(p_donly, 1);
        int pc = ETR_PB_PNONE;
        if (d->sampled) {
            ADD(s_n, 1);
            double px = 0; int near = 0; const int why = screen(d, in, &px, &near);
            if (why >= 0) ADD(s_why[why], 1);
            else {
                pc = etr_vkn_prebig_pcls(px, near); if (near) ADD(s_near_d, 1); ADD(s_px[pc], (uint64_t)(px * PX_FIX)); ADD(s_px_ic[ic], (uint64_t)(px * PX_FIX));
                // [5.9 2.12] pixels a triangle of this draw (its area over all its triangles), its level from the walk's draw map
                const uint32_t tris = d->count / 3;
                int lv = etr_vkn_tpp_level_of ? etr_vkn_tpp_level_of(d->ib, d->count) : -1; if (lv < 0 || lv > 4) lv = 5;
                const double x = tris ? px / (double)tris : 1e9;
                const int xc = near ? ETR_TPP_NEAR : x < 0.25 ? 0 : x < 1 ? 1 : x < 4 ? 2 : x < 16 ? 3 : x < 64 ? 4 : 5;
                ADD(x_tri[lv][xc], tris); ADD(x_px[lv], (uint64_t)(px * PX_FIX)); ADD(x_n[lv], 1);
            }
            ADD(s_cross[pc][ic], 1); ADD(s_idx[pc], d->count);
            if (d->stamp) vq_push(d->stamp, fr, ic, pc);
        }
        tw_put(tw_hash(d->ib, d->count), ic, pc, fr);
        if (d->rec) tw_put(tw_hash(d->rec, 0xffffffffu), ic, pc, fr);
    } else if (role == 2) {
        ADD(o_draw[ds], 1);
        int tic = 0, tpc = 0, got;
        if (d->indirect) { ADD(o_ind, 1); got = d->rec && tw_get(tw_hash(d->rec, 0xffffffffu), fr, &tic, &tpc); if (got) ADD(o_ind_tw, 1); }
        else { ADD(o_idx[ds], d->count); got = tw_get(tw_hash(d->ib, d->count), fr, &tic, &tpc); }
        if (got) { ADD(o_tw[ds][tpc], 1); ADD(o_tw_ic[ds][tic], 1); }
        else ADD(o_notw[ds], 1);
    }
}

// ---------------------------------------------------------------- the census
static const char *ds_name(int s, char *b, size_t n) {
    if (!s) { snprintf(b, n, "no test"); return b; }
    snprintf(b, n, "%s%s", k_fn[(s - 1) & 7], (s - 1) & 8 ? "+write" : ""); return b;
}
static uint64_t L(au64 *a) { return atomic_load_explicit(a, RLX); }
void etr_vkn_prebig_census(void) {
    if (!g_on) return;
    const uint64_t f = frame_now(), pf = L(&p_frames);
    const double fr = pf ? (double)pf : 1.0;
    pthread_mutex_lock(&g_vmu); vq_resolve(f, 0); pthread_mutex_unlock(&g_vmu);
    // pre-pass: every draw
    uint64_t pd = 0, px_all = 0, pi = 0, sn = 0, sx = 0, sidx = 0; char b[160];
    for (int k = 0; k < ETR_PB_IC; k++) { pd += L(&p_draw[k]); pi += L(&p_idx[k]); }
    for (int p = 0; p < ETR_PB_PC; p++) { sidx += L(&s_idx[p]); for (int k = 0; k < ETR_PB_IC; k++) sx += L(&s_cross[p][k]); if (p != ETR_PB_PNONE) px_all += L(&s_px[p]); }
    sn = L(&s_n);
    const double D = pd ? (double)pd : 1.0, I = pi ? (double)pi : 1.0, P = px_all ? (double)px_all : 1.0;
    char ics[512]; int o = 0;
    for (int k = 0; k < ETR_PB_IC; k++) o += snprintf(ics + o, sizeof ics - (size_t)o, "%s%s %.1f/%.1f/%.1f", k ? ", " : "", k_ic[k], 100.0 * (double)L(&p_draw[k]) / D, 100.0 * (double)L(&p_idx[k]) / I, 100.0 * (double)L(&s_px_ic[k]) / P);
    const uint64_t nodata = L(&s_cross[ETR_PB_PNONE][0]) + L(&s_cross[ETR_PB_PNONE][1]) + L(&s_cross[ETR_PB_PNONE][2]) + L(&s_cross[ETR_PB_PNONE][3]) + L(&s_cross[ETR_PB_PNONE][4]) + L(&s_cross[ETR_PB_PNONE][5]);
    char whys[512]; o = 0;
    for (int w = 0; w < WHY_N; w++) if (L(&s_why[w])) o += snprintf(whys + o, sizeof whys - (size_t)o, "%s%s %llu", o ? ", " : "", k_why[w], (unsigned long long)L(&s_why[w]));
    LOG("[vkn] prebig [2.6 count] pre-pass (DEPTH_OCCLUSION + chunks): draws %.1f a frame (depth-only %.1f, with colour %.1f; \"в\" writer %.1f, own fragment stage %.1f, plain %.1f; indirect %.1f), "
        "indices %.3f M a frame; by indices (draws / indices / pixels %%): %s; sampled %llu (%.0f %% with a screen size, %llu triangles evaluated; no data: %s; near the camera %llu)",
        (double)pd / fr, (double)L(&p_donly) / fr, (double)L(&p_colour) / fr, (double)L(&p_kind[1]) / fr, (double)L(&p_kind[2]) / fr, (double)L(&p_kind[0]) / fr, (double)L(&p_ind) / fr,
        (double)pi / fr / 1e6, ics, (unsigned long long)sn, sn ? 100.0 * (double)(sx - nodata) / (double)sn : 0.0, (unsigned long long)L(&s_tris), o ? whys : "none", (unsigned long long)L(&s_near_d));
    // by pixel classes (sampled, with data): draws / indices / pixels and the visibility of their brackets
    const double SM = sx > nodata ? (double)(sx - nodata) : 1.0; uint64_t sidx_d = sidx - L(&s_idx[ETR_PB_PNONE]); const double SI = sidx_d ? (double)sidx_d : 1.0;
    char pcs[1024]; o = 0;
    for (int p = 0; p < ETR_PB_PC; p++) {
        uint64_t n = 0; for (int k = 0; k < ETR_PB_IC; k++) n += L(&s_cross[p][k]);
        const uint64_t vv = L(&v_pc[p][0]), vh = L(&v_pc[p][1]), vu = L(&v_pc[p][2]);
        if (p == ETR_PB_PNONE) o += snprintf(pcs + o, sizeof pcs - (size_t)o, "; %s: %llu draws (hidden %.0f %% of %llu checked)", k_pc[p], (unsigned long long)n, vv + vh ? 100.0 * (double)vh / (double)(vv + vh) : 0.0, (unsigned long long)(vv + vh));
        else o += snprintf(pcs + o, sizeof pcs - (size_t)o, "%s%s %.1f/%.1f/%.1f (hidden %.0f %%, unknown %llu)", p ? ", " : "", k_pc[p], 100.0 * (double)n / SM, 100.0 * (double)L(&s_idx[p]) / SI,
                           100.0 * (double)L(&s_px[p]) / P, vv + vh ? 100.0 * (double)vh / (double)(vv + vh) : 0.0, (unsigned long long)vu);
    }
    LOG("[vkn] prebig [2.6 count] pre-pass by screen size (sampled draws with data: draws / indices / pixels %%, their brackets hidden): %s; pixels a draw (all with data) %.0f; flags lost %llu",
        pcs, SM > 0 ? (double)px_all / PX_FIX / SM : 0.0, (unsigned long long)L(&v_lost));
    // the policies
    char pol[1400]; o = 0;
    static const int kT[4] = {2, 3, 4, 5};   // pixel classes below 64 / 256 / 1K / 4K
    static const char *const kTn[4] = {"64", "256", "1K", "4K"};
    for (int t = 0; t < 4; t++) {
        uint64_t n = 0, ix = 0, pxs = 0, vv = 0, vh = 0;
        for (int p = 0; p < kT[t]; p++) { for (int k = 0; k < ETR_PB_IC; k++) n += L(&s_cross[p][k]); ix += L(&s_idx[p]); pxs += L(&s_px[p]); vv += L(&v_pc[p][0]); vh += L(&v_pc[p][1]); }
        uint64_t eq = 0, nw = 0;   // OPAQUE twins of those (EQUAL / a test without a write)
        for (int s = 1; s < ETR_PB_DC; s++) for (int p = 0; p < kT[t]; p++) { const uint64_t c = L(&o_tw[s][p]); if (((s - 1) & 7) == 2) eq += c; else if (!((s - 1) & 8)) nw += c; }
        o += snprintf(pol + o, sizeof pol - (size_t)o, "%spixels < %s: draws %.1f %%, indices %.1f %%, pixels %.2f %%, hidden %.0f %%, OPAQUE twins EQUAL %.1f / test without write %.1f a frame",
                      t ? "; " : "", kTn[t], 100.0 * (double)n / SM, 100.0 * (double)ix / SI, 100.0 * (double)pxs / P, vv + vh ? 100.0 * (double)vh / (double)(vv + vh) : 0.0, (double)eq / fr, (double)nw / fr);
    }
    for (int t = 0; t < 2; t++) {   // indices < 256 / < 1K: every draw
        const int kc = t ? 3 : 2; uint64_t n = 0, ix = 0, pxs = 0, vv = 0, vh = 0, eq = 0, nw = 0;
        for (int k = 0; k < kc; k++) { n += L(&p_draw[k]); ix += L(&p_idx[k]); pxs += L(&s_px_ic[k]); vv += L(&v_ic[k][0]); vh += L(&v_ic[k][1]); }
        for (int s = 1; s < ETR_PB_DC; s++) for (int k = 0; k < kc; k++) { const uint64_t c = L(&o_tw_ic[s][k]); if (((s - 1) & 7) == 2) eq += c; else if (!((s - 1) & 8)) nw += c; }
        o += snprintf(pol + o, sizeof pol - (size_t)o, "; indices < %s: draws %.1f %%, indices %.1f %%, pixels %.2f %%, hidden %.0f %%, OPAQUE twins EQUAL %.1f / test without write %.1f a frame",
                      t ? "1K" : "256", 100.0 * (double)n / D, 100.0 * (double)ix / I, 100.0 * (double)pxs / P, vv + vh ? 100.0 * (double)vh / (double)(vv + vh) : 0.0, (double)eq / fr, (double)nw / fr);
    }
    LOG("[vkn] prebig [2.6 count] policies (what leaves the pre-pass): %s", pol);
    // OPAQUE depth states, the pre-pass's own
    uint64_t od = 0, oi = 0, tw = 0, ntw = 0; for (int s = 0; s < ETR_PB_DC; s++) { od += L(&o_draw[s]); oi += L(&o_idx[s]); ntw += L(&o_notw[s]); for (int p = 0; p < ETR_PB_PC; p++) tw += L(&o_tw[s][p]); }
    char ods[1024]; o = 0;
    for (int s = 0; s < ETR_PB_DC; s++) if (L(&o_draw[s])) o += snprintf(ods + o, sizeof ods - (size_t)o, "%s%s %.1f/%.1f", o ? ", " : "", ds_name(s, b, sizeof b), od ? 100.0 * (double)L(&o_draw[s]) / (double)od : 0.0, oi ? 100.0 * (double)L(&o_idx[s]) / (double)oi : 0.0);
    char pds[512]; int q = 0; for (int s = 0; s < ETR_PB_DC; s++) if (L(&p_ds[s])) q += snprintf(pds + q, sizeof pds - (size_t)q, "%s%s %.1f", q ? ", " : "", ds_name(s, b, sizeof b), 100.0 * (double)L(&p_ds[s]) / D);
    LOG("[vkn] prebig [2.6 count] OPAQUE (+ chunks): draws %.1f a frame (indirect %.1f), depth states (draws / indices %%): %s; pre-pass twin found %.1f %% (indirect: %.1f a frame by the record), none %.1f a frame; "
        "pre-pass depth states (draws %%): %s; twin table: keys %llu, repeated in a frame %.1f a frame, full %llu",
        (double)od / fr, (double)L(&o_ind) / fr, o ? ods : "-", tw + ntw ? 100.0 * (double)tw / (double)(tw + ntw) : 0.0, (double)L(&o_ind_tw) / fr, (double)ntw / fr, q ? pds : "-", (unsigned long long)L(&t_fill), (double)L(&t_repeat) / fr,
        (unsigned long long)L(&t_full));
    // [5.9 2.12] measured pixels a triangle (sampled pre-pass draws with a screen size), by level of detail
    static const char *const kx[ETR_TPP_PC] = {"<0.25", "<1", "<4", "<16", "<64", ">=64", "near"};
    static const char *const kl[ETR_TPP_LV] = {"LOD0", "LOD1", "LOD2", "LOD3", "LOD4", "not mapped"};
    uint64_t xt[ETR_TPP_LV] = {0}, xa = 0; double xc[ETR_TPP_PC] = {0};
    for (int l = 0; l < ETR_TPP_LV; l++) for (int c = 0; c < ETR_TPP_PC; c++) { const uint64_t v = L(&x_tri[l][c]); xt[l] += v; xa += v; xc[c] += (double)v; }
    if (xa) {
        char xs[512], ls[900]; int xo = 0, lo = 0;
        for (int c = 0; c < ETR_TPP_PC; c++) xo += snprintf(xs + xo, sizeof xs - (size_t)xo, "%s%s %.1f", c ? ", " : "", kx[c], 100.0 * xc[c] / (double)xa);
        for (int l = 0; l < ETR_TPP_LV; l++) {
            if (!xt[l]) continue;
            const double lt = (double)xt[l];
            lo += snprintf(ls + lo, sizeof ls - (size_t)lo, "%s%s: draws %llu, triangles %.1f %%, %.2f px a triangle, below 1 px %.1f %%, below 4 px %.1f %%", lo ? "; " : "",
                           kl[l], (unsigned long long)L(&x_n[l]), 100.0 * lt / (double)xa,
                           (double)L(&x_px[l]) / PX_FIX / lt, 100.0 * (double)(L(&x_tri[l][0]) + L(&x_tri[l][1])) / lt, 100.0 * (double)(L(&x_tri[l][0]) + L(&x_tri[l][1]) + L(&x_tri[l][2])) / lt);
        }
        LOG("[vkn] prebig [5.9 tris/px] sampled pre-pass draws with a screen size: %.3f M triangles; share by measured pixels a triangle (the draw's raster area over "
            "all its triangles): %s %%; by level (DM_VK_NATIVE_TPP=1 maps the pieces): %s", (double)xa / 1e6, xs, ls);
    }
}

// ---------------------------------------------------------------- host-test doors
uint64_t etr_vkn_prebig_stat(const char *n) {
    uint64_t s = 0;
    if (!strcmp(n, "pre_draws")) { for (int k = 0; k < ETR_PB_IC; k++) s += L(&p_draw[k]); return s; }
    if (!strcmp(n, "pre_idx")) { for (int k = 0; k < ETR_PB_IC; k++) s += L(&p_idx[k]); return s; }
    if (!strcmp(n, "sampled")) return L(&s_n);
    if (!strcmp(n, "nodata")) { for (int k = 0; k < ETR_PB_IC; k++) s += L(&s_cross[ETR_PB_PNONE][k]); return s; }
    if (!strcmp(n, "vis")) { for (int p = 0; p < ETR_PB_PC; p++) s += L(&v_pc[p][0]); return s; }
    if (!strcmp(n, "hidden")) { for (int p = 0; p < ETR_PB_PC; p++) s += L(&v_pc[p][1]); return s; }
    if (!strcmp(n, "unknown")) { for (int p = 0; p < ETR_PB_PC; p++) s += L(&v_pc[p][2]); return s; }
    if (!strcmp(n, "op_draws")) { for (int d = 0; d < ETR_PB_DC; d++) s += L(&o_draw[d]); return s; }
    if (!strcmp(n, "op_twins")) { for (int d = 0; d < ETR_PB_DC; d++) for (int p = 0; p < ETR_PB_PC; p++) s += L(&o_tw[d][p]); return s; }
    if (!strcmp(n, "op_notw")) { for (int d = 0; d < ETR_PB_DC; d++) s += L(&o_notw[d]); return s; }
    if (!strcmp(n, "op_eq_twin_small")) { for (int p = 0; p < 3; p++) s += L(&o_tw[1 + 2][p]); return s; }   // EQUAL without a write, twin < 256 px
    if (!strcmp(n, "repeat")) return L(&t_repeat);
    if (!strcmp(n, "op_ind_tw")) return L(&o_ind_tw);
    if (!strcmp(n, "tpp_tri")) { for (int l = 0; l < ETR_TPP_LV; l++) for (int c = 0; c < ETR_TPP_PC; c++) s += L(&x_tri[l][c]); return s; }   // [5.9 2.12]
    if (!strncmp(n, "tpp_lv", 6)) { const int l = atoi(n + 6) % ETR_TPP_LV; for (int c = 0; c < ETR_TPP_PC; c++) s += L(&x_tri[l][c]); return s; }
    if (!strncmp(n, "tpp_pc", 6)) { const int c = atoi(n + 6) % ETR_TPP_PC; for (int l = 0; l < ETR_TPP_LV; l++) s += L(&x_tri[l][c]); return s; }
    if (!strcmp(n, "px16")) { for (int p = 0; p < ETR_PB_PNONE; p++) s += L(&s_px[p]); return s; }
    if (!strncmp(n, "pc", 2)) { const int p = atoi(n + 2) % ETR_PB_PC; for (int k = 0; k < ETR_PB_IC; k++) s += L(&s_cross[p][k]); return s; }
    if (!strncmp(n, "op_ds", 5)) return L(&o_draw[atoi(n + 5) % ETR_PB_DC]);
    return 0;
}
void etr_vkn_prebig_test_reset(int on, int every, int tris) {
#define Z(a) memset((void *)(a), 0, sizeof(a))
    Z(p_draw); Z(p_idx); Z(p_kind); Z(p_ds); Z(s_cross); Z(s_idx); Z(s_px); Z(s_px_ic); Z(s_why); Z(v_pc); Z(v_ic); Z(o_draw); Z(o_idx); Z(o_tw); Z(o_tw_ic); Z(o_notw);
    Z(tw_key); Z(tw_frame); Z(tw_ic); Z(tw_pc); Z(g_cnt); Z(x_tri); Z(x_px); Z(x_n);
#undef Z
    atomic_store(&p_ind, 0); atomic_store(&p_donly, 0); atomic_store(&p_colour, 0); atomic_store(&s_n, 0); atomic_store(&s_tris, 0); atomic_store(&s_near_d, 0);
    atomic_store(&v_lost, 0); atomic_store(&o_ind, 0); atomic_store(&o_ind_tw, 0); atomic_store(&t_full, 0); atomic_store(&t_repeat, 0); atomic_store(&t_fill, 0); atomic_store(&p_frames, 0); atomic_store(&g_lastf, 0);
    g_vh = g_vt = 0; g_on = on; g_every = every > 0 ? every : 1; g_tris = tris > 0 ? tris : 1;
}
void etr_vkn_prebig_test_frame(uint64_t f) { g_tframe = f; g_tframe_on = 1; }
void etr_vkn_prebig_test_flags(const uint32_t *ring, uint32_t n) { g_tring = ring; g_tring_n = n; }
#endif
