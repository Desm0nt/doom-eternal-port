// [ETERNAL route B, 5.9 2.12] Triangles a pixel: the census of the LOD geometry and the far-only LOD bias (what and why: hle_etr_vkn_tpp.h).
// The world layout is hle_etr_vkn_smerge.c's (image of update v983040, capstone): entity i - flags u64 [world+0xa8][i] (surfaces
// (f >> 44 & 0x3ffff) + k, k < (f >> 32 & 0xfff)), level u8 [world+0x48][i], mask *[world+0x120][i], bounds 6 floats [world+0x30] + 0x18 i
// (min xyz, max xyz: the job's distance), thresholds [world+0x138] + 0x34 i + 0x14..0x20; surface idx - pieces u32 [[world+0x23f0] + 12 idx
// + 8] >> 4 & 0xff, geometry of level L [[world+0x2480] + 40 idx + 8 L] (pieces of 0x148 bytes: indices u32 +0xc4, index pool u16 +0x84,
// offsets u32 +0x78 / i32 +0x4c: hle_etr_vkn_wrap.c idx_addr), the pass records 12 bytes [world+0x24b0] (pre-pass) / [world+0x2498]
// (shading) + 12 idx (program word = program << 22 | vertex format << 10). The view (the block's P[0]): fov deg [[P0+0x20]+0x28], the
// camera xyz P0+0xb0 (0x3322514 / 0x332266c). The job's k = r_lodScale * r_lodModeWidth * 0.5 / tan(fov / 2) (0x3322510..0x3322554).
#include "hle.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__) && !defined(DM_HOST_TEST)
#include <sys/mman.h>
#include <unistd.h>
#endif
#include "hle_etr_vkn_tpp.h"
#include "hle_etr_vkn_lod.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { G_POOLTAB = 0x78e4518, CV_MODEW = 0x76a7ec8, CV_SCALE = 0x76a7f40, CV_FOV = 0x6948dd0,
       W_BOUNDS = 0x30, W_LOD = 0x48, W_FLAGS = 0xa8, W_MASK = 0x120, W_THR = 0x138, W_DESC = 0x23f0, W_GEO = 0x2480, W_SHADE = 0x2498, W_PRE = 0x24b0,
       ENT_MAX = 0x4000, IDX_MAX = 0x40000, PIECE_MAX = 64, GEO_SZ = 0x148, MAP_BITS = 15, MAP_N = 1 << MAP_BITS, MAP_PROBE = 16, TOP_MAX = 16 };

// ---------------------------------------------------------------- pure
int etr_vkn_tpp_want(const float t[4], float k, float d, int bias) {
    // the patched code: level 2 tests T1 at bias >= 1 (the fmul NOP keeps k*T1), the pair (level 3, level 4) is read from +0x1c / +0x18 / +0x14
    const float t2 = bias >= 1 ? t[0] : t[1];
    const float t3 = bias == 2 ? t[0] : bias == 1 ? t[1] : t[2], t4 = bias == 2 ? t[1] : bias == 1 ? t[2] : t[3];
    const float s1 = k * t[0], s2 = k * t2, s3 = k * t3, s4 = k * t4;
    int l = s1 < d && s1 > 0.0f;   // (a NaN compares false: fcmp + cset mi / gt)
    if (s2 > 0.0f && s2 < d) l = 2;
    if (s3 > 0.0f && s3 < d) l = 3;
    if (s4 > 0.0f && s4 < d) l = 4;
    return l;
}
int etr_vkn_tpp_pick(unsigned mask, int want) {
    const uint32_t m = mask & 0xffu, up = 0xfffffffeu << want;
    const uint32_t below = m & ~up, above = m & up;
    uint32_t lvl = 5, diff = 0xffffffffu;
    if (below) { lvl = 31u - (uint32_t)__builtin_clz(below); diff = (uint32_t)want - lvl; if (!diff) return (int)lvl; }
    if (above) { const uint32_t lo = (uint32_t)__builtin_ctz(above); if (!(diff <= lo - (uint32_t)want)) lvl = lo; }
    return (int)lvl;
}
int etr_vkn_tpp_pcls(double x, int near) {
    if (near) return ETR_TPP_NEAR;
    return x < 0.25 ? 0 : x < 1 ? 1 : x < 4 ? 2 : x < 16 ? 3 : x < 64 ? 4 : 5;
}
float etr_vkn_tpp_box_dist(const float b[6], const float c[3]) {
    float s = 0.0f;
    for (int a = 0; a < 3; a++) { const float v = fmaxf(b[a] - c[a], 0.0f) + fmaxf(c[a] - b[3 + a], 0.0f); s += v * v; }
    return s > 1.1754944e-38f ? sqrtf(s) : 0.0f;
}
double etr_vkn_tpp_sphere_px(double D, double r, double f, double screen, int *near) {
    *near = 0;
    if (!(r > 0.0)) return 0.0;
    if (D <= r) { *near = 1; return screen; }
    const double rp = f * r / sqrt(D * D - r * r), px = M_PI * rp * rp;
    return px < screen ? px : screen;
}

// ---------------------------------------------------------------- reads
static inline uint64_t U64(uint64_t p, uint64_t o) { uint64_t v; memcpy(&v, (const void *)(uintptr_t)(p + o), 8); return v; }
static inline uint32_t U32(uint64_t p, uint64_t o) { uint32_t v; memcpy(&v, (const void *)(uintptr_t)(p + o), 4); return v; }
static inline uint16_t U16(uint64_t p, uint64_t o) { uint16_t v; memcpy(&v, (const void *)(uintptr_t)(p + o), 2); return v; }
static inline float F32(uint64_t p, uint64_t o) { float v; memcpy(&v, (const void *)(uintptr_t)(p + o), 4); return v; }

// ---------------------------------------------------------------- the draw map (index address + count -> level), double-buffered
static _Atomic uint64_t m_key[2][MAP_N];
static _Atomic uint8_t m_lv[2][MAP_N];
static _Atomic int m_cur;
static uint64_t map_hash(uint64_t ib, uint32_t count) { uint64_t k = (ib ^ ((uint64_t)count << 44) ^ count) * 0x9e3779b97f4a7c15ull; return k ? k : 1; }
static int map_put(int t, uint64_t ib, uint32_t count, int lv) {
    const uint64_t key = map_hash(ib, count);
    uint32_t h = (uint32_t)(key >> (64 - MAP_BITS));
    for (int p = 0; p < MAP_PROBE; p++, h = (h + 1) & (MAP_N - 1)) {
        const uint64_t k = atomic_load_explicit(&m_key[t][h], RLX);
        if (k && k != key) continue;
        atomic_store_explicit(&m_lv[t][h], (uint8_t)lv, RLX);
        atomic_store_explicit(&m_key[t][h], key, memory_order_release);
        return 1;
    }
    return 0;
}
int etr_vkn_tpp_level_of(uint64_t ib, uint32_t count) {
    const int t = atomic_load_explicit(&m_cur, memory_order_acquire);
    if (t < 0) return -1;
    const uint64_t key = map_hash(ib, count);
    uint32_t h = (uint32_t)(key >> (64 - MAP_BITS));
    for (int p = 0; p < MAP_PROBE; p++, h = (h + 1) & (MAP_N - 1)) {
        const uint64_t k = atomic_load_explicit(&m_key[t][h], memory_order_acquire);
        if (!k) return -1;
        if (k == key) return atomic_load_explicit(&m_lv[t][h], RLX);
    }
    return -1;
}

// ---------------------------------------------------------------- the walk
typedef struct { uint64_t key; double tri, px, save1; uint32_t inst, prog; uint8_t lmin, lmax, mask; float dmin; } tp_m;
static tp_m g_ms[ENT_MAX];
static int mcmp_key(const void *x, const void *y) { const tp_m *a = x, *b = y; return a->key < b->key ? -1 : a->key > b->key; }
static int mcmp_tri(const void *x, const void *y) { const tp_m *a = x, *b = y; return a->tri > b->tri ? -1 : a->tri < b->tri; }

typedef struct { uint64_t geot, desc, pre, sh; } tp_tabs;
// triangles of an entity's surfaces at level L: the pre-pass table's, the shading table's; *have = some surface has geometry there
static void tris_at(const tp_tabs *T, uint32_t base, uint32_t cnt, int L, double *tp, double *ts, int *have, uint64_t *first_geo, uint32_t *prog) {
    *tp = *ts = 0; *have = 0;
    if (L < 0 || L > 4) return;
    for (uint32_t s = 0; s < cnt; s++) {
        const uint32_t idx = base + s;
        if (idx >= IDX_MAX) break;
        const uint32_t np = T->desc ? U32(T->desc, 12 * (uint64_t)idx + 8) >> 4 & 0xff : 1;
        const uint64_t geo = U64(T->geot, 40 * (uint64_t)idx + 8 * (uint64_t)L);
        if (!geo || !np) continue;
        *have = 1;
        if (first_geo && !*first_geo) { *first_geo = geo; if (prog && T->pre) *prog = U32(T->pre, 12 * (uint64_t)idx) >> 22; }
        uint64_t ix = 0;
        for (uint32_t j = 0; j < np && j < PIECE_MAX; j++) ix += U32(geo + (uint64_t)j * GEO_SZ, 0xc4);
        const int hp = T->pre && (U32(T->pre, 12 * (uint64_t)idx) | U32(T->pre, 12 * (uint64_t)idx + 4) | U32(T->pre, 12 * (uint64_t)idx + 8));
        const int hs = T->sh && (U32(T->sh, 12 * (uint64_t)idx) | U32(T->sh, 12 * (uint64_t)idx + 4) | U32(T->sh, 12 * (uint64_t)idx + 8));
        if (hp) *tp += (double)(ix / 3);
        if (hs) *ts += (double)(ix / 3);
    }
}
// the draw map: the pieces of level L with a pre-pass record
static void map_level(const tp_tabs *T, const uint8_t *pooltab, int t, uint32_t base, uint32_t cnt, int L, etr_vkn_tpp_res *r) {
    for (uint32_t s = 0; s < cnt; s++) {
        const uint32_t idx = base + s;
        if (idx >= IDX_MAX) break;
        if (!T->pre || !(U32(T->pre, 12 * (uint64_t)idx) | U32(T->pre, 12 * (uint64_t)idx + 4) | U32(T->pre, 12 * (uint64_t)idx + 8))) continue;
        const uint32_t np = T->desc ? U32(T->desc, 12 * (uint64_t)idx + 8) >> 4 & 0xff : 1;
        const uint64_t geo = U64(T->geot, 40 * (uint64_t)idx + 8 * (uint64_t)L);
        if (!geo) continue;
        for (uint32_t j = 0; j < np && j < PIECE_MAX; j++) {
            const uint64_t g = geo + (uint64_t)j * GEO_SZ, pool = U64((uint64_t)(uintptr_t)pooltab, 8ull * U16(g, 0x84));
            if (!pool) continue;
            const uint64_t ib = U64(pool, 8) + U32(g, 0x78) + (uint64_t)(int64_t)(int32_t)U32(g, 0x4c);
            if (map_put(t, ib, U32(g, 0xc4), L)) r->mapped++; else r->map_full++;
        }
    }
}

static const char *const k_pc[ETR_TPP_PC] = {"<0.25", "<1", "<4", "<16", "<64", ">=64", "near"};

int etr_vkn_tpp_scan(const etr_vkn_tpp_in *in, etr_vkn_tpp_res *r, char out[4][2048]) {
    memset(r, 0, sizeof *r);
    for (int q = 0; q < 4; q++) out[q][0] = 0;
    if (!in || !in->param) { snprintf(out[0], 2048, "no LOD job block"); return -1; }
    const uint64_t P = in->param, vp = U64(P, 0), lst = U64(P, 0x10);
    const int n = (int)U32(P, 0x20);
    if (!vp || !lst) { snprintf(out[0], 2048, "no view / list"); return -1; }
    const uint64_t world = U64(vp, 0x30), fovp = U64(vp, 0x20);
    if (!world || !fovp) { snprintf(out[0], 2048, "no world / view"); return -1; }
    const uint64_t lodp = U64(world, W_LOD), bnd = U64(world, W_BOUNDS), flags = U64(world, W_FLAGS), maskp = U64(world, W_MASK), thr = U64(world, W_THR);
    const tp_tabs T = {U64(world, W_GEO), U64(world, W_DESC), U64(world, W_PRE), U64(world, W_SHADE)};
    if (!flags || !T.geot || !lodp || !bnd || !thr) { snprintf(out[0], 2048, "no entity tables"); return -1; }
    if (n <= 0 || n > ENT_MAX) { snprintf(out[0], 2048, "list %d (between frames)", n); return 0; }
    const float fov = F32(fovp, 0x28), fov2 = F32(fovp, 0x2c), cam[3] = {F32(vp, 0xb0), F32(vp, 0xb4), F32(vp, 0xb8)};
    const float tn = tanf(fov * 0.5f * 0.017453292f);
    const float k = in->mode_width > 0 && tn > 0 ? in->lod_scale * ((float)in->mode_width * 0.5f / tn) : 0.0f;
    const float k_sw = tn > 0 ? 1.0f * (1920.0f * (in->w > 0 ? (float)in->w / 1280.0f : 1.0f) * 0.5f / tn) : 0.0f;   // [wide 3.12] the Switch's k at the same vertical FOV (fov = the wider fovX of a Hor+ output W: r_lodModeWidth 1920 x W / 1280, hle_etr_wide.c)
    const double W = in->w > 0 ? in->w : 1280, H = in->h > 0 ? in->h : 720, screen = W * H, f = tn > 0 ? W * 0.5 / (double)tn : 0.0;
    const double pxt = in->pxt > 0 ? in->pxt : 4.0;
    r->fov = fov; r->k = k; r->k_sw = k_sw;
    // the draw map: the back table
    const int back = in->pooltab ? 1 - (atomic_load_explicit(&m_cur, RLX) & 1) : -1;
    if (back >= 0) for (int h = 0; h < MAP_N; h++) atomic_store_explicit(&m_key[back][h], 0, RLX);
    uint32_t nm = 0;
    for (int e = 0; e < n; e++) {
        const uint32_t i = U32(lst, 4 * (uint64_t)e);
        if (i >= IDX_MAX) { r->bad++; continue; }
        const int lv = *(const uint8_t *)(uintptr_t)(lodp + i);
        if (lv > 4) { r->bad++; continue; }
        const uint64_t fl = U64(flags, 8 * (uint64_t)i), mp = maskp ? U64(maskp, 8 * (uint64_t)i) : 0;
        const uint32_t cnt = (uint32_t)(fl >> 32 & 0xfff), base = (uint32_t)(fl >> 44 & 0x3ffff);
        const unsigned mask = mp ? *(const uint8_t *)(uintptr_t)mp : 1u;
        const int multi = __builtin_popcount(mask & 0x1f) > 1;
        float t[4], b[6];
        memcpy(t, (const void *)(uintptr_t)(thr + 0x34 * (uint64_t)i + 0x14), sizeof t);
        memcpy(b, (const void *)(uintptr_t)(bnd + 0x18 * (uint64_t)i), sizeof b);
        r->ents++; r->multi += multi;
        double tp, ts; int have; uint64_t g0 = 0; uint32_t prog = 0;
        tris_at(&T, base, cnt, lv, &tp, &ts, &have, &g0, &prog);
        if (!have) { r->nogeo++; continue; }
        { uint64_t gz = 0; double a, c; int hz; tris_at(&T, base, cnt, 0, &a, &c, &hz, &gz, NULL); if (gz) g0 = gz; }   // the model: its LOD0 geometry
        if (back >= 0) map_level(&T, in->pooltab, back, base, cnt, lv, r);
        // the replica of the job (distance to the bounds; the thresholds x k; the nearest existing level)
        const float d = etr_vkn_tpp_box_dist(b, cam);
        int pk[3];
        for (int s = 0; s < 3; s++) pk[s] = etr_vkn_tpp_pick(mask, etr_vkn_tpp_want(t, k, d, s));
        if (multi && k > 0) {
            r->agree_n++; r->agree += pk[in->bias >= 0 && in->bias <= 2 ? in->bias : 0] == lv;
            const int sw = etr_vkn_tpp_pick(mask, etr_vkn_tpp_want(t, k_sw, d, 0));
            if (lv < sw) r->sw_heavier++; else if (lv > sw) r->sw_lighter++;
        }
        // the bias against the unbiased replica
        double t0p = 0, t0s = 0; int h0 = 0;
        if (multi && k > 0) tris_at(&T, base, cnt, pk[0], &t0p, &t0s, &h0, NULL, NULL);
        double save1 = 0;
        for (int s = 1; s < 3 && multi && k > 0; s++) {
            if (pk[s] == pk[0]) continue;
            double xp, xs; int hx; tris_at(&T, base, cnt, pk[s], &xp, &xs, &hx, NULL, NULL);
            r->b_ent[s]++; r->b_pre[s] += t0p - xp; r->b_sh[s] += t0s - xs; if (!hx && h0) r->b_empty[s]++;
            if (s == 1) save1 = t0p - xp;
        }
        // the screen: the bounds' circumscribed sphere
        const float cx = 0.5f * (b[0] + b[3]) - cam[0], cy = 0.5f * (b[1] + b[4]) - cam[1], cz = 0.5f * (b[2] + b[5]) - cam[2];
        const float ex = 0.5f * (b[3] - b[0]), ey = 0.5f * (b[4] - b[1]), ez = 0.5f * (b[5] - b[2]);
        int near = 0;
        const double px = etr_vkn_tpp_sphere_px(sqrt((double)cx * cx + (double)cy * cy + (double)cz * cz), sqrt((double)ex * ex + (double)ey * ey + (double)ez * ez), f, screen, &near);
        r->near += near; r->px += px; r->tri_pre += tp; r->tri_sh += ts;
        const double x = tp > 0 ? px / tp : 1e9;
        const int pc = etr_vkn_tpp_pcls(x, near);
        r->pc_tri[pc] += tp; r->pc_ent[pc] += 1;
        r->lv_tri[lv] += tp; r->lv_ent[lv] += 1; r->lv_sh[lv] += ts;
        if (!near && x < pxt && tp > 0) {
            r->small_tri += tp; r->small_sh += ts;
            if (nm < ENT_MAX) {
                tp_m *m = &g_ms[nm++];
                m->key = g0; m->tri = tp; m->px = px; m->save1 = save1; m->inst = 1; m->prog = prog; m->lmin = m->lmax = (uint8_t)lv; m->mask = (uint8_t)mask; m->dmin = d;
            }
        }
    }
    if (back >= 0) atomic_store_explicit(&m_cur, back, memory_order_release);
    // the models among the small ones
    qsort(g_ms, nm, sizeof *g_ms, mcmp_key);
    uint32_t nmod = 0;
    for (uint32_t q = 0; q < nm; q++) {
        if (nmod && g_ms[nmod - 1].key == g_ms[q].key) {
            tp_m *a = &g_ms[nmod - 1]; const tp_m *c = &g_ms[q];
            a->tri += c->tri; a->px += c->px; a->save1 += c->save1; a->inst++;
            if (c->lmin < a->lmin) a->lmin = c->lmin;
            if (c->lmax > a->lmax) a->lmax = c->lmax;
            if (c->dmin < a->dmin) a->dmin = c->dmin;
        } else g_ms[nmod++] = g_ms[q];
    }
    qsort(g_ms, nmod, sizeof *g_ms, mcmp_tri);
    r->models = nmod;
    // the lines
    const double TP = r->tri_pre > 0 ? r->tri_pre : 1, TS = r->tri_sh > 0 ? r->tri_sh : 1;
    snprintf(out[0], 2048, "inputs: view fov %.2f deg (+0x2c %.2f), g_fov %.1f, r_lodModeWidth %d, r_lodScale %.3f -> k %.1f; Switch dock (r_lodScale 1.0, "
             "r_lodModeWidth 1920, the same fov) k %.1f -> %s; DM_VK_NATIVE_LODBIAS=%d; the replica of the job's choice = the engine's level for %u of %u "
             "multi-level entities (%.1f %%); the engine finer than the Switch-dock replica %u, coarser %u; visible %u (multi-level %u, bad %u, "
             "no geometry at their level %u, camera inside the bounds %u); draw map %u pieces (full %u)",
             (double)fov, (double)fov2, (double)in->g_fov, in->mode_width, (double)in->lod_scale, (double)k, (double)k_sw,
             k > 0 && fabsf(k - k_sw) <= 1e-3f * k_sw ? "the same" : "DIFFERENT", in->bias, r->agree, r->agree_n, r->agree_n ? 100.0 * r->agree / r->agree_n : 0.0,
             r->sw_heavier, r->sw_lighter, r->ents, r->multi, r->bad, r->nogeo, r->near, r->mapped, r->map_full);
    char pcs[600]; int o = 0;
    for (int c = 0; c < ETR_TPP_PC; c++) o += snprintf(pcs + o, sizeof pcs - (size_t)o, "%s%s %.1f %% (%.0f)", c ? ", " : "", k_pc[c], 100.0 * r->pc_tri[c] / TP, r->pc_ent[c]);
    char lvs[400]; o = 0;
    for (int l = 0; l < 5; l++) o += snprintf(lvs + o, sizeof lvs - (size_t)o, "%s%d: %.0f / %.1f %% / %.1f %%", l ? ", " : "", l, r->lv_ent[l], 100.0 * r->lv_tri[l] / TP, 100.0 * r->lv_sh[l] / TS);
    snprintf(out[1], 2048, "triangles: pre-pass table %.3f M, shading table %.3f M (before its visibility) on a %.0fx%.0f scene = %.2f pre-pass triangles a pixel; "
             "upper-bound pixels a triangle (bounds sphere), share of pre-pass triangles (entities): %s; by level (entities / pre-pass %% / shading %%): %s; "
             "small (< %.2g px a triangle): %.1f %% of pre-pass triangles (%.3f M), shading %.3f M",
             r->tri_pre / 1e6, r->tri_sh / 1e6, W, H, r->tri_pre / screen, pcs, lvs, pxt, 100.0 * r->small_tri / TP, r->small_tri / 1e6, r->small_sh / 1e6);
    snprintf(out[2], 2048, "bias against the unbiased replica (only entities past their first threshold move; nothing dropped): +1: entities %u, pre-pass -%.3f M "
             "triangles (-%.1f %%), shading -%.3f M (-%.1f %%), to a level without geometry %u; +2: entities %u, pre-pass -%.3f M (-%.1f %%), shading -%.3f M "
             "(-%.1f %%), to a level without geometry %u; active DM_VK_NATIVE_LODBIAS=%d",
             r->b_ent[1], r->b_pre[1] / 1e6, 100.0 * r->b_pre[1] / TP, r->b_sh[1] / 1e6, 100.0 * r->b_sh[1] / TS, r->b_empty[1],
             r->b_ent[2], r->b_pre[2] / 1e6, 100.0 * r->b_pre[2] / TP, r->b_sh[2] / 1e6, 100.0 * r->b_sh[2] / TS, r->b_empty[2], in->bias);
    o = snprintf(out[3], 2048, "eaters (small on screen, by model = its LOD0 geometry; pre-pass triangles): %u models", nmod);
    const uint32_t top = in->detail >= 2 ? TOP_MAX : 8;
    for (uint32_t q = 0; q < nmod && q < top && o < 1900; q++) {
        const tp_m *m = &g_ms[q];
        o += snprintf(out[3] + o, 2048 - (size_t)o, "; #%u m%05llx x%u %.1fK tris %.0f px (%.2f px/tri) level %u-%u of m%02x prog %u dist %.0f, +1 -%.1fK",
                      q + 1, (unsigned long long)(m->key >> 4 & 0xfffff), m->inst, m->tri / 1e3, m->px, m->tri > 0 ? m->px / m->tri : 0.0, m->lmin, m->lmax, m->mask,
                      m->prog, (double)m->dmin, m->save1 / 1e3);
    }
    return (int)r->ents;
}

// ---------------------------------------------------------------- the game
static int g_mode, g_bias;
static uint8_t *g_base;
static uint64_t g_runs;
static float g_pxt = 4.0f;
int etr_vkn_tpp_bias(void) { return g_bias; }

// the bias sites: job A (0x33223f0) and job B (0x3322e10): the T1 pair (anchor), the fmul of T2, the T3/T4 pair
static const uint32_t k_site[2][3] = {{0x3322948, 0x332295c, 0x3322974}, {0x33239f0, 0x3323a04, 0x3323a1c}};
static const uint32_t k_word[3] = {0x2d428901, 0x1e220901, 0x2d438901};   // ldp s1, s2, [x8, #0x14]; fmul s1, s8, s2; ldp s1, s2, [x8, #0x1c]
int etr_vkn_tpp_patch_words(uint32_t *a_fmul, uint32_t *a_ldp, int bias) {
    if (bias != 1 && bias != 2) return 0;
    *a_fmul = 0xd503201f;                             // nop: s1 keeps k * T1 for the level-2 test
    *a_ldp = bias == 1 ? 0x2d430901 : 0x2d428901;     // ldp s1, s2, [x8, #0x18] (T2, T3) / [x8, #0x14] (T1, T2)
    return 1;
}
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }

int etr_vkn_tpp_install(uint8_t *base, uint64_t size) {
    g_base = base;
    g_mode = env_int("DM_VK_NATIVE_TPP", 0); if (g_mode < 0 || g_mode > 2) g_mode = 0;
    const char *px = getenv("DM_VK_NATIVE_TPP_PXT"); if (px && *px) { g_pxt = strtof(px, NULL); if (!(g_pxt > 0)) g_pxt = 4.0f; }
    g_bias = env_int("DM_VK_NATIVE_LODBIAS", 1); if (g_bias < 0 || g_bias > 2) g_bias = 1;   // [owner 2.12] default 1: "leave it on, weak devices will gain" (s66 stand GPU -1.6, play67 combat -0.3..0.4; no visible difference); =0 = the engine choice
    atomic_store(&m_cur, -1);
    if (g_bias) {
#if defined(__aarch64__) && !defined(DM_HOST_TEST)
        int ok = base && size > 0x3323a20;
        for (int j = 0; j < 2 && ok; j++) for (int s = 0; s < 3 && ok; s++) ok = !memcmp(base + k_site[j][s], &k_word[s], 4);
        if (!ok) { LOG(RED "[vkn] tpp [5.9]: DM_VK_NATIVE_LODBIAS=%d: the LOD jobs are not the expected build: no bias", g_bias); g_bias = 0; }
        else {
            uint32_t wf, wl; etr_vkn_tpp_patch_words(&wf, &wl, g_bias);
            const uintptr_t pg = (uintptr_t)getpagesize();
            for (int j = 0; j < 2 && g_bias; j++) {
                uint8_t *a = base + k_site[j][1], *z = base + k_site[j][2] + 4;
                const uintptr_t lo = (uintptr_t)a & ~(pg - 1), hi = ((uintptr_t)z + pg - 1) & ~(pg - 1);
                if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) { LOG(RED "[vkn] tpp [5.9]: mprotect RW failed: no bias"); g_bias = 0; break; }
                memcpy(base + k_site[j][1], &wf, 4); memcpy(base + k_site[j][2], &wl, 4);
                if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[vkn] tpp: cannot restore RX of patched game text");
                __builtin___clear_cache((char *)a, (char *)z);
            }
        }
#else
        (void)size; (void)k_site; (void)k_word;
#endif
    }
    if (g_bias) LOG("[vkn] tpp [5.9]: DM_VK_NATIVE_LODBIAS=%d: the LOD jobs main+0x33223f0 / +0x3322e10 read the threshold of level j+%d where level j's lies: "
                    "entities past their first threshold go %d level(s) coarser (to the nearest existing one), nearer ones keep LOD0", g_bias, g_bias, g_bias);
    if (g_mode) LOG("[vkn] tpp [5.9]: DM_VK_NATIVE_TPP=%d: a walk of the visible entities' LOD geometry every 10 s (triangles by pixels a triangle, by level; the bias "
                    "+1 / +2 against the replica of the job; the eaters below %.2g px a triangle, DM_VK_NATIVE_TPP_PXT); the draw map for the prebig line",
                    g_mode, (double)g_pxt);
    return g_bias;
}

unsigned dm_etr_wide_w(void) __attribute__((weak));   // [wide 3.12] hle_etr_wide.c: the output width (1280 = the Switch's)
void etr_vkn_tpp_census(void) {
    if (!g_mode) return;
    const uint64_t p = etr_vkn_lod_param(0), runs = etr_vkn_lod_runs(0);
    if (!p) { LOG("[vkn] tpp [5.9]: no LOD job block (DM_VK_NATIVE_LODCENSUS=0 or not run yet)"); return; }
    if (runs == g_runs) { LOG("[vkn] tpp [5.9]: the LOD job did not run since the last walk (menu / load): no walk"); return; }
    g_runs = runs;
    etr_vkn_tpp_in in; memset(&in, 0, sizeof in);
    in.param = p; in.bias = g_bias; in.w = dm_etr_wide_w ? (int)dm_etr_wide_w() : 1280; in.h = 720; in.pxt = g_pxt; in.detail = g_mode;   // [wide 3.12] the output width
    if (g_base) {
        const uint64_t mw = U64((uint64_t)(uintptr_t)g_base, CV_MODEW), sc = U64((uint64_t)(uintptr_t)g_base, CV_SCALE), fv = U64((uint64_t)(uintptr_t)g_base, CV_FOV);
        if (mw) in.mode_width = (int)U32(mw, 8);
        if (sc) in.lod_scale = F32(sc, 0xc);
        if (fv) in.g_fov = F32(fv, 0xc);
        in.pooltab = g_base + G_POOLTAB;
    }
    static etr_vkn_tpp_res r;
    static char out[4][2048];
    etr_vkn_tpp_scan(&in, &r, out);
    for (int q = 0; q < 4; q++) if (out[q][0]) LOG("[vkn] tpp [5.9] %s", out[q]);
}
