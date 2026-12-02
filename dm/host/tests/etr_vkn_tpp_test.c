// [5.9 2.12] Host test of hle_etr_vkn_tpp.c: the replica of the LOD job (want / pick against a brute force of "the nearest existing level,
// ties to the finer"; the bias read the way the patched code reads), the distance to the bounds, the sphere's pixels, and one walk of a fake
// render world in the image's layout (hle_etr_vkn_smerge.c / _tpp.c headers): triangles by level and by pixels a triangle, the replica's
// agreement, the Switch-dock comparison, the bias estimate (+1 / +2, a level without geometry), the eaters by model, the draw map.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hle_etr_vkn_tpp.h"
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static int brute_pick(unsigned m, int want) {   // the nearest set bit of m (0..7) to want, ties to the lower; 5 = none
    int best = 5, bd = 99;
    for (int l = 0; l < 8; l++) if (m >> l & 1) { const int dd = l > want ? l - want : want - l; if (dd < bd) { bd = dd; best = l; } }
    return best;
}

enum { NE = 8, NSURF = 64, GEO_SZ = 0x148 };
static uint64_t P[8], vp[0x100 / 8], world[0x2600 / 8], pooltab[16], pool[4][4];
static float view[16], bounds[NE * 6];
static uint8_t lod[NE], thr[NE * 0x34];
static uint8_t m5 = 0x1f, m_02 = 0x05, m_014 = 0x13;
static const uint8_t *mask[NE];
static uint64_t flags[NE];
static uint8_t desc[12 * NSURF], geot[40 * NSURF], pre[12 * NSURF], shade[12 * NSURF];
static uint32_t list[NE];
static uint8_t geo[5][2 * GEO_SZ], geo_rock[5][GEO_SZ], geo_big[GEO_SZ];
static void W64(void *p, size_t o, uint64_t v) { memcpy((uint8_t *)p + o, &v, 8); }
static void W32(void *p, size_t o, uint32_t v) { memcpy((uint8_t *)p + o, &v, 4); }
static void W16(void *p, size_t o, uint16_t v) { memcpy((uint8_t *)p + o, &v, 2); }
static void mk_geo(uint8_t *g, int pieces, uint32_t ioff, uint32_t icount) {
    for (int j = 0; j < pieces; j++, g += GEO_SZ) { W16(g, 0x84, 2); W32(g, 0x78, ioff + 0x1000 * (uint32_t)j); W32(g, 0x4c, 0x10); W32(g, 0xc4, icount); }
}
static void surf(uint32_t idx, int L, const uint8_t *g, uint32_t pieces, int has_pre, int has_sh) {
    W32(desc, 12 * idx + 8, pieces << 4);
    W64(geot, 40 * idx + 8 * (size_t)L, (uint64_t)(uintptr_t)g);
    if (has_pre) { W32(pre, 12 * idx, 7u << 22 | 3u << 10); W32(pre, 12 * idx + 4, 0x100); }
    if (has_sh) { W32(shade, 12 * idx, 9u << 22); W32(shade, 12 * idx + 4, 0x200); }
}
static void ent(int e, float x, float half, const uint8_t *m, uint32_t base, uint32_t ns, float t0, float t1, float t2, float t3) {
    flags[e] = (uint64_t)base << 44 | (uint64_t)ns << 32;
    mask[e] = m;
    const float b[6] = {x - half, -half, -half, x + half, half, half}; memcpy(bounds + 6 * e, b, sizeof b);
    const float t[4] = {t0, t1, t2, t3}; memcpy(thr + 0x34 * e + 0x14, t, sizeof t);
}

#include <pthread.h>
static _Atomic int g_stop;
static void *th_look(void *a) {
    (void)a; unsigned hits = 0;
    while (!g_stop) hits += etr_vkn_tpp_level_of(0x40000000ull + 0x20000 + 0x10, 750) == 2;
    return (void *)(uintptr_t)hits;
}
static void run_threads(const etr_vkn_tpp_in *in) {
    static etr_vkn_tpp_res r; static char out[4][2048];
    pthread_t th[3];
    for (int k = 0; k < 3; k++) pthread_create(&th[k], NULL, th_look, NULL);
    for (int k = 0; k < 20; k++) etr_vkn_tpp_scan(in, &r, out);
    g_stop = 1;
    for (int k = 0; k < 3; k++) pthread_join(th[k], NULL);
    CHECK(etr_vkn_tpp_level_of(0x40000000ull + 0x20000 + 0x10, 750) == 2, "after the threads");
}

int main(void) {
    // ---- want: thresholds 10/20/30/40, k = 1
    const float t[4] = {10, 20, 30, 40}, tz[4] = {0, 20, 0, 0};
    static const int w0[5] = {0, 1, 2, 3, 4}, w1[5] = {0, 2, 3, 4, 4}, w2[5] = {0, 3, 4, 4, 4};
    for (int q = 0; q < 5; q++) {
        const float d = 5.0f + 10.0f * (float)q;
        CHECK(etr_vkn_tpp_want(t, 1, d, 0) == w0[q] && etr_vkn_tpp_want(t, 1, d, 1) == w1[q] && etr_vkn_tpp_want(t, 1, d, 2) == w2[q], "want d %g: %d %d %d", (double)d,
              etr_vkn_tpp_want(t, 1, d, 0), etr_vkn_tpp_want(t, 1, d, 1), etr_vkn_tpp_want(t, 1, d, 2));
    }
    CHECK(etr_vkn_tpp_want(t, 2, 25, 0) == 1, "k scales the thresholds");
    CHECK(etr_vkn_tpp_want(tz, 1, 25, 0) == 2 && etr_vkn_tpp_want(tz, 1, 25, 1) == 3 && etr_vkn_tpp_want(tz, 1, 15, 1) == 0, "zero thresholds");
    CHECK(etr_vkn_tpp_want(t, 1, NAN, 0) == 0 && etr_vkn_tpp_want(t, 0, 100, 0) == 0, "NaN / k 0");
    // ---- pick against the brute force (masks of 5 levels, every wanted level)
    int bad = 0;
    for (unsigned m = 0; m < 32; m++) for (int w = 0; w <= 4; w++) if (etr_vkn_tpp_pick(m, w) != brute_pick(m, w)) { if (bad++ < 5) printf("pick m%02x w%d: %d, brute %d\n", m, w, etr_vkn_tpp_pick(m, w), brute_pick(m, w)); }
    CHECK(!bad, "pick differs from the brute force %d times", bad);
    CHECK(etr_vkn_tpp_pick(0x05, 1) == 0 && etr_vkn_tpp_pick(0x11, 3) == 4 && etr_vkn_tpp_pick(0x0c, 0) == 2 && etr_vkn_tpp_pick(0, 2) == 5, "pick cases");
    // ---- the distance to the bounds, the sphere
    const float bx[6] = {0, 0, 0, 2, 2, 2}, c1[3] = {5, 1, 1}, c2[3] = {1, 1, 1}, c3[3] = {5, 6, 1};
    CHECK(fabsf(etr_vkn_tpp_box_dist(bx, c1) - 3) < 1e-5f && etr_vkn_tpp_box_dist(bx, c2) == 0 && fabsf(etr_vkn_tpp_box_dist(bx, c3) - 5) < 1e-5f, "box distance");
    int near = 0;
    double px = etr_vkn_tpp_sphere_px(100, 1, 640, 921600, &near);
    CHECK(!near && fabs(px - M_PI * 6.4 * 6.4) < 0.05, "sphere px %g", px);
    CHECK(etr_vkn_tpp_sphere_px(0.5, 1, 640, 921600, &near) == 921600 && near, "inside");
    CHECK(etr_vkn_tpp_sphere_px(1.001, 1, 640, 921600, &near) == 921600 && !near, "cut to the screen");
    CHECK(etr_vkn_tpp_pcls(0.1, 0) == 0 && etr_vkn_tpp_pcls(3, 0) == 2 && etr_vkn_tpp_pcls(100, 0) == 5 && etr_vkn_tpp_pcls(0.1, 1) == ETR_TPP_NEAR, "classes");
    uint32_t wf = 0, wl = 0;
    CHECK(etr_vkn_tpp_patch_words(&wf, &wl, 1) && wf == 0xd503201f && wl == 0x2d430901, "bias 1 words");
    CHECK(etr_vkn_tpp_patch_words(&wf, &wl, 2) && wl == 0x2d428901 && !etr_vkn_tpp_patch_words(&wf, &wl, 0), "bias 2 / 0 words");

    // ---- a fake world: camera at the origin looking along +x (only the distance matters), fov 90 -> tan 1, k = 1 * 1920 / 2 = 960
    // thresholds are in "distance / k" units: an entity at distance 4800 with thresholds 4 / 8 / 12 / 16 -> 4800 / 960 = 5 -> level 1
    for (int l = 0; l < 5; l++) { mk_geo(geo[l], 2, 0x10000u * (uint32_t)l, (uint32_t)(3000 >> l)); mk_geo(geo_rock[l], 1, 0x80000u + 0x10000u * (uint32_t)l, (uint32_t)(600 >> l)); }
    mk_geo(geo_big, 1, 0xf0000, 30000);
    // e0: 5 levels (two surfaces: pre + shading, shading only), distance 4800 (level 1); e1: one level (no mask), near-ish big
    // e2, e3: the same rock model (mask 0x1f) far away -> small on screen; e4: mask 0x05 (levels 0, 2) at "level 1" distance -> picks 0;
    // e5: mask 0x13 (0, 1, 4), level 1 -> the bias moves it to 4, which has no geometry; e6: an engine level that disagrees with the replica
    // e7: index past the table (bad)
    for (int l = 0; l < 5; l++) { surf(0, l, geo[l], 2, 1, 1); surf(1, l, geo[l], 1, 0, 1); }
    ent(0, 4800, 50, &m5, 0, 2, 4, 8, 12, 16); lod[0] = 1;
    surf(10, 0, geo_big, 1, 1, 1); ent(1, 300, 100, NULL, 10, 1, 0, 0, 0, 0); lod[1] = 0;
    for (int l = 0; l < 5; l++) { surf(20, l, geo_rock[l], 1, 1, 1); surf(30, l, geo_rock[l], 1, 1, 1); }
    ent(2, 40000, 1, &m5, 20, 1, 4, 8, 12, 16); lod[2] = 4;     // 40000 / 960 = 41.7 -> level 4
    ent(3, 9000, 1, &m5, 30, 1, 4, 8, 12, 16); lod[3] = 2;      // 9.4 -> level 2
    surf(40, 0, geo[0], 2, 1, 1); surf(40, 2, geo[2], 2, 1, 1);
    ent(4, 4800, 50, &m_02, 40, 1, 4, 8, 12, 16); lod[4] = 0;   // want 1, mask {0, 2}: tie -> 0
    surf(50, 0, geo[0], 2, 1, 1); surf(50, 1, geo[1], 2, 1, 1);   // level 4 in the mask, no geometry
    ent(5, 4800, 50, &m_014, 50, 1, 4, 8, 12, 16); lod[5] = 1;
    surf(60, 0, geo[0], 2, 1, 1); surf(60, 3, geo[3], 2, 1, 1); surf(60, 2, geo[2], 2, 1, 1);
    ent(6, 4800, 50, &m5, 60, 1, 4, 8, 12, 16); lod[6] = 3;     // the replica says 1: disagrees
    for (int e = 0; e < 7; e++) list[e] = (uint32_t)e;
    list[7] = 0x50000;
    P[0] = (uint64_t)(uintptr_t)vp; P[2] = (uint64_t)(uintptr_t)list; W32(P, 0x20, NE);
    W64(vp, 0x30, (uint64_t)(uintptr_t)world); W64(vp, 0x20, (uint64_t)(uintptr_t)view);
    view[0x28 / 4] = 90.0f; view[0x2c / 4] = 58.7f;
    memset((uint8_t *)vp + 0xb0, 0, 12);
    W64(world, 0x30, (uint64_t)(uintptr_t)bounds); W64(world, 0x48, (uint64_t)(uintptr_t)lod); W64(world, 0xa8, (uint64_t)(uintptr_t)flags);
    W64(world, 0x120, (uint64_t)(uintptr_t)mask); W64(world, 0x138, (uint64_t)(uintptr_t)thr); W64(world, 0x23f0, (uint64_t)(uintptr_t)desc);
    W64(world, 0x2480, (uint64_t)(uintptr_t)geot); W64(world, 0x2498, (uint64_t)(uintptr_t)shade); W64(world, 0x24b0, (uint64_t)(uintptr_t)pre);
    pool[2][1] = 0x40000000ull; pooltab[2] = (uint64_t)(uintptr_t)pool[2];

    etr_vkn_tpp_in in; memset(&in, 0, sizeof in);
    in.param = (uint64_t)(uintptr_t)P; in.pooltab = (const uint8_t *)pooltab; in.mode_width = 1920; in.lod_scale = 1.0f; in.g_fov = 90; in.w = 1280; in.h = 720; in.pxt = 4; in.detail = 2;
    CHECK(etr_vkn_tpp_level_of(0x40000010, 3000) == -1, "no map before a walk");
    static etr_vkn_tpp_res r; static char out[4][2048];
    const int n = etr_vkn_tpp_scan(&in, &r, out);
    for (int q = 0; q < 4; q++) printf("%d: %s\n", q, out[q]);
    CHECK(n == 7 && r.ents == 7 && r.bad == 1 && r.nogeo == 0, "n %d ents %u bad %u nogeo %u", n, r.ents, r.bad, r.nogeo);
    CHECK(fabsf(r.k - 960.0f) < 0.1f && fabsf(r.k_sw - 960.0f) < 0.1f && strstr(out[0], "-> the same"), "k %g sw %g", (double)r.k, (double)r.k_sw);
    // multi-level: e0, e2, e3, e4, e5, e6 (e1 has no mask); the replica agrees with all but e6
    CHECK(r.multi == 6 && r.agree_n == 6 && r.agree == 5, "agree %u of %u (multi %u)", r.agree, r.agree_n, r.multi);
    CHECK(r.sw_heavier == 0 && r.sw_lighter == 1, "against the Switch dock: finer %u coarser %u", r.sw_heavier, r.sw_lighter);
    // pre-pass triangles at the engine's level: e0 L1 surface 0: 2 pieces x 1500 / 3; e1 10000; e2 L4: 37/3 = 12; e3 L2: 50; e4 L0 2000; e5 L1 1000; e6 L3 2 x 375 / 3 = 250
    const double tp = 1000 + 10000 + 12 + 50 + 2000 + 1000 + 250;
    CHECK(fabs(r.tri_pre - tp) < 0.5, "pre-pass tris %g (want %g)", r.tri_pre, tp);
    CHECK(fabs(r.tri_sh - (tp + 500)) < 0.5, "shading tris %g", r.tri_sh);   // e0's second surface is shading only (L1: 1 piece x 1500 / 3)
    CHECK(r.lv_ent[0] == 2 && r.lv_ent[1] == 2 && r.lv_ent[2] == 1 && r.lv_ent[3] == 1 && r.lv_ent[4] == 1, "levels %g %g %g %g %g", r.lv_ent[0], r.lv_ent[1], r.lv_ent[2], r.lv_ent[3], r.lv_ent[4]);
    // bias +1 against the replica: e0 1 -> 2 (1000 -> 500), e2 4 -> 4, e3 2 -> 3 (50 -> 25), e4 0 (want 2: mask has 2 -> 2: 2000 -> 1000 ... want 1 -> 2 with bias),
    // e5 1 -> want 2 -> nearest of {0,1,4}: 1 (tie 1 vs ... 2-1 = 1, 4-2 = 2) stays 1; e6 replica 1 -> 2 (2000 -> 1000: its L1 geometry absent -> 0 tris)
    CHECK(r.b_ent[1] == 4, "bias +1 moves %u", r.b_ent[1]);
    // +2: e5 want 3 -> {0,1,4}: 4 (1 away) vs 1 (2 away) -> 4: no geometry there
    CHECK(r.b_empty[2] == 1 && r.b_empty[1] == 0, "to an empty level: +1 %u, +2 %u", r.b_empty[1], r.b_empty[2]);
    // the small ones: the rocks (one model, 2 instances), far
    CHECK(r.models == 2 && strstr(out[3], "x4 ") && strstr(out[3], "x2 "), "eaters: %u %s", r.models, out[3]);   // geo[0] (e0 e4 e5 e6) and the rock
    // the draw map: e0's level-1 pieces (pool 2 + 0x10000 + 0x10; count 1500)
    CHECK(r.mapped > 0 && r.map_full == 0, "mapped %u full %u", r.mapped, r.map_full);
    CHECK(etr_vkn_tpp_level_of(0x40000000ull + 0x10000 + 0x10, 1500) == 1, "map e0 L1 -> %d", etr_vkn_tpp_level_of(0x40000000ull + 0x10000 + 0x10, 1500));
    CHECK(etr_vkn_tpp_level_of(0x40000000ull + 0x10000 + 0x10, 1499) == -1, "a different count is not mapped");
    CHECK(etr_vkn_tpp_level_of(0x40000000ull + 0xf0000 + 0x10, 30000) == 0, "map e1 L0");
    // the bias active: the replica follows (+1): e0 at 2 now
    lod[0] = 2; lod[3] = 3; lod[4] = 2; lod[6] = 2; in.bias = 1;
    etr_vkn_tpp_scan(&in, &r, out);
    printf("bias 1: %s\n", out[0]);
    CHECK(r.agree == 6, "bias 1: the replica agrees with %u", r.agree);
    CHECK(etr_vkn_tpp_level_of(0x40000000ull + 0x30000 + 0x10, 375) == -1 && etr_vkn_tpp_level_of(0x40000000ull + 0x20000 + 0x10, 750) == 2, "map follows the walk");   // e6 left L3
    // the draw side on 3 threads while the walk rebuilds the map (TSan)
    run_threads(&in);
    // the Switch dock differs: r_lodModeWidth 1280
    in.bias = 0; in.mode_width = 1280; lod[0] = 1;
    etr_vkn_tpp_scan(&in, &r, out);
    CHECK(strstr(out[0], "DIFFERENT"), "inputs: %s", out[0]);
    // no list, no world
    W32(P, 0x20, 0); CHECK(etr_vkn_tpp_scan(&in, &r, out) == 0 && strstr(out[0], "between frames"), "empty");
    in.param = 0; CHECK(etr_vkn_tpp_scan(&in, &r, out) == -1, "no block");
    // the game side on the host: no patch, the switch remembered
    setenv("DM_VK_NATIVE_LODBIAS", "1", 1); setenv("DM_VK_NATIVE_TPP", "1", 1);
    CHECK(etr_vkn_tpp_install(NULL, 0) == 1 && etr_vkn_tpp_bias() == 1, "install");
    etr_vkn_tpp_census();
    printf("%s\n", fails ? "FAILED" : "OK etr_vkn_tpp_test");
    return fails != 0;
}
