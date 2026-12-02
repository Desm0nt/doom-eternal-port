// [ETERNAL route B] Host test of roadmap 2.6's census (dm/host/hle_etr_vkn_prebig.c with dm/gfx/vkn/vkn_pso.c for the word decode):
//   pure    classes, roles, depth states from pipeline words, the clipped area, the flag verdict, one triangle's measure;
//   note    pre-pass draws (with / without screen data: the compute cull's functions are absent here, so a sampled draw has "no data"),
//           the twin table (OPAQUE finds its pre-pass twin; the depth state of an EQUAL twin), the visibility queue (the flag ring read
//           LAG frames later: visible / hidden / overwritten), repeats in a frame;
//   threads 4 pre-pass threads + 2 OPAQUE threads note at once (TSan), then the census prints.
// x86 Linux (WSL gcc), plain / ASan / TSan (dm/host/tests/etr_vkn_test.sh).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../hle_etr_vkn_prebig.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
#define NEAR(a, b, e) do { g_checks++; const double _a = (a), _b = (b); if (_a < _b - (e) || _a > _b + (e)) { g_fails++; printf("FAIL %s:%d: %s = %f, want %f\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

// pipeline words (vkn_pso.c: bit 6 = depth write off, bit 51 = depth test off, bits 13-14 = LEQUAL / GEQUAL / ALWAYS / EQUAL)
#define W_LEQ_WRITE 0ull
#define W_EQ_NOWRITE ((1ull << 6) | (3ull << 13))
#define W_GEQ_NOWRITE ((1ull << 6) | (1ull << 13))
#define W_NOTEST (1ull << 51)

static void run_pure(void) {
    CHECK_EQ(etr_vkn_prebig_icls(0), 0); CHECK_EQ(etr_vkn_prebig_icls(63), 0); CHECK_EQ(etr_vkn_prebig_icls(64), 1); CHECK_EQ(etr_vkn_prebig_icls(255), 1);
    CHECK_EQ(etr_vkn_prebig_icls(1023), 2); CHECK_EQ(etr_vkn_prebig_icls(4096), 4); CHECK_EQ(etr_vkn_prebig_icls(1u << 20), 5);
    CHECK_EQ(etr_vkn_prebig_pcls(0, 0), 0); CHECK_EQ(etr_vkn_prebig_pcls(15.9, 0), 0); CHECK_EQ(etr_vkn_prebig_pcls(16, 0), 1); CHECK_EQ(etr_vkn_prebig_pcls(255, 0), 2);
    CHECK_EQ(etr_vkn_prebig_pcls(1000, 0), 3); CHECK_EQ(etr_vkn_prebig_pcls(4000, 0), 4); CHECK_EQ(etr_vkn_prebig_pcls(16000, 0), 5); CHECK_EQ(etr_vkn_prebig_pcls(1e6, 0), 6);
    CHECK_EQ(etr_vkn_prebig_pcls(1, 1), 6);   // near the camera = big
    CHECK_EQ(etr_vkn_prebig_role(5), 1); CHECK_EQ(etr_vkn_prebig_role(13), 1); CHECK_EQ(etr_vkn_prebig_role(16), 1); CHECK_EQ(etr_vkn_prebig_role(7), 2);
    CHECK_EQ(etr_vkn_prebig_role(17), 2); CHECK_EQ(etr_vkn_prebig_role(20), 2); CHECK_EQ(etr_vkn_prebig_role(6), 0); CHECK_EQ(etr_vkn_prebig_role(21), 0); CHECK_EQ(etr_vkn_prebig_role(0), 0);
    CHECK_EQ(etr_vkn_prebig_dstate(W_LEQ_WRITE, 1), 1 + 8 + 3);   // LEQUAL (4) + write
    CHECK_EQ(etr_vkn_prebig_dstate(W_EQ_NOWRITE, 1), 1 + 2);      // EQUAL (3), no write
    CHECK_EQ(etr_vkn_prebig_dstate(W_GEQ_NOWRITE, 1), 1 + 6);     // GEQUAL (7)
    CHECK_EQ(etr_vkn_prebig_dstate(W_NOTEST, 1), 0); CHECK_EQ(etr_vkn_prebig_dstate(W_LEQ_WRITE, 0), 0);
    // the clipped area
    const float r[4] = {0, 0, 100, 100};
    const float t1[6] = {10, 10, 30, 10, 10, 30}; NEAR(etr_vkn_prebig_clip_area(t1, r), 200.0, 1e-3);
    const float t2[6] = {-50, -50, 150, -50, -50, 150}; NEAR(etr_vkn_prebig_clip_area(t2, r), 5000.0, 1e-2);   // hypotenuse x + y = 100: half the square
    const float t3[6] = {0, 0, 200, 0, 0, 200}; NEAR(etr_vkn_prebig_clip_area(t3, r), 10000.0, 1e-2);   // hypotenuse x + y = 200: the square is inside
    const float t4[6] = {200, 200, 300, 200, 200, 300}; NEAR(etr_vkn_prebig_clip_area(t4, r), 0.0, 1e-6);
    const float t5[6] = {50, -10, 110, 50, 50, 110}; CHECK(etr_vkn_prebig_clip_area(t5, r) > 0 && etr_vkn_prebig_clip_area(t5, r) < 3600.0);
    const float t6[6] = {0, 0, 1.0f / 0.0f, 0, 0, 10}; NEAR(etr_vkn_prebig_clip_area(t6, r), 0.0, 1e-9);   // garbage: nothing
    // the flag verdict
    CHECK_EQ(etr_vkn_prebig_flag(77, 77), 1); CHECK_EQ(etr_vkn_prebig_flag(0, 77), 0); CHECK_EQ(etr_vkn_prebig_flag(77 - 32768, 77), 0); CHECK_EQ(etr_vkn_prebig_flag(77 + 32768, 77), -1);
    // one triangle's measure
    etr_vkn_pb_meas m; memset(&m, 0, sizeof m);
    etr_vkn_prebig_tri(&m, t1, ETR_NC_T_VISIBLE, 0, r); etr_vkn_prebig_tri(&m, t1, ETR_NC_T_BACK, 0, r); etr_vkn_prebig_tri(&m, t1, ETR_NC_T_FRUSTUM, 0, r);
    etr_vkn_prebig_tri(&m, t1, ETR_NC_T_SMALL, 0, r); etr_vkn_prebig_tri(&m, t1, ETR_NC_T_VISIBLE, 1, r);
    CHECK_EQ(m.tris, 5); CHECK_EQ(m.vis, 1); CHECK_EQ(m.near, 1); NEAR(m.area, 200.0, 1e-3);
}

static etr_vkn_prebig_draw mk(int ctx, uint32_t count, uint64_t ib, uint64_t word, uint32_t stamp) {
    etr_vkn_prebig_draw d; memset(&d, 0, sizeof d);
    d.ctx = ctx; d.count = count; d.ib = ib; d.word = word; d.has_depth = 1; d.stamp = stamp; d.kind = stamp ? 1 : 0; d.w = 1280; d.h = 720; d.vp[2] = 1280; d.vp[3] = 720;
    return d;
}
static uint32_t g_ring[32768];
static void run_note(void) {
    etr_vkn_prebig_test_reset(1, 1, 64);
    etr_vkn_prebig_test_flags(g_ring, 32768);
    memset(g_ring, 0, sizeof g_ring);
    etr_vkn_prebig_test_frame(100);
    // the pre-pass: 3 draws, each sampled (EVERY 1); stamps 10 (visible), 11 (hidden), 12 (overwritten by a newer bracket)
    const uint32_t st[3] = {10, 11, 12}; const uint32_t cnt[3] = {120, 3000, 60000};
    for (int k = 0; k < 3; k++) {
        etr_vkn_prebig_draw d = mk(5, cnt[k], 0x1000 + 0x100 * (uint64_t)k, W_LEQ_WRITE, st[k]);
        d.sampled = (uint8_t)etr_vkn_prebig_sample(5);
        CHECK_EQ(d.sampled, 1);
        etr_vkn_prebig_note(&d, NULL);
    }
    CHECK_EQ(etr_vkn_prebig_stat("pre_draws"), 3); CHECK_EQ(etr_vkn_prebig_stat("pre_idx"), 120 + 3000 + 60000);
    CHECK_EQ(etr_vkn_prebig_stat("sampled"), 3); CHECK_EQ(etr_vkn_prebig_stat("nodata"), 3);   // no compute cull linked: no screen size
    // OPAQUE: the twins (EQUAL without a write, LEQUAL + write), one without a twin, one indirect
    etr_vkn_prebig_draw o = mk(7, 120, 0x1000, W_EQ_NOWRITE, 0); etr_vkn_prebig_note(&o, NULL);
    o = mk(17, 3000, 0x1100, W_LEQ_WRITE, 0); etr_vkn_prebig_note(&o, NULL);
    o = mk(7, 999, 0x9999, W_EQ_NOWRITE, 0); etr_vkn_prebig_note(&o, NULL);
    o = mk(7, 0, 0x1000, W_EQ_NOWRITE, 0); o.indirect = 1; etr_vkn_prebig_note(&o, NULL);
    CHECK_EQ(etr_vkn_prebig_stat("op_draws"), 4); CHECK_EQ(etr_vkn_prebig_stat("op_twins"), 2); CHECK_EQ(etr_vkn_prebig_stat("op_notw"), 2);   // (the indirect one names no record)
    CHECK_EQ(etr_vkn_prebig_stat("op_ds3"), 3); CHECK_EQ(etr_vkn_prebig_stat("op_ds12"), 1);
    // a twin of a far frame is not one
    etr_vkn_prebig_test_frame(110); o = mk(7, 120, 0x1000, W_EQ_NOWRITE, 0); etr_vkn_prebig_note(&o, NULL);
    CHECK_EQ(etr_vkn_prebig_stat("op_notw"), 3);
    // the flags come back; LAG frames later the queue is read
    g_ring[10] = 10; g_ring[11] = 11 - 32768; g_ring[12] = 12 + 32768;
    etr_vkn_prebig_test_frame(103);   // (110 above did not resolve: nothing was pushed since)
    etr_vkn_prebig_draw d = mk(5, 50, 0x5000, W_LEQ_WRITE, 13); d.sampled = (uint8_t)etr_vkn_prebig_sample(5); etr_vkn_prebig_note(&d, NULL);
    CHECK_EQ(etr_vkn_prebig_stat("vis") + etr_vkn_prebig_stat("hidden") + etr_vkn_prebig_stat("unknown"), 0);   // too early
    etr_vkn_prebig_test_frame(105);
    d = mk(5, 50, 0x5000, W_LEQ_WRITE, 14); d.sampled = 1; etr_vkn_prebig_note(&d, NULL);
    CHECK_EQ(etr_vkn_prebig_stat("vis"), 1); CHECK_EQ(etr_vkn_prebig_stat("hidden"), 1); CHECK_EQ(etr_vkn_prebig_stat("unknown"), 1);
    // the same key twice in one frame: a repeat
    d = mk(5, 50, 0x5000, W_LEQ_WRITE, 0); etr_vkn_prebig_note(&d, NULL);
    CHECK_EQ(etr_vkn_prebig_stat("repeat"), 1);
    // DM_VK_NATIVE_CULL: OPAQUE draws from the record the pre-pass draw's GS word names
    etr_vkn_prebig_test_frame(120);
    d = mk(5, 900, 0x6000, W_LEQ_WRITE, 0); d.rec = 0xabc0; etr_vkn_prebig_note(&d, NULL);
    const uint64_t tw0 = etr_vkn_prebig_stat("op_twins");
    o = mk(7, 0, 0x7777, W_EQ_NOWRITE, 0); o.indirect = 1; o.rec = 0xabc0; etr_vkn_prebig_note(&o, NULL);
    o = mk(7, 0, 0x7777, W_EQ_NOWRITE, 0); o.indirect = 1; o.rec = 0xabd4; etr_vkn_prebig_note(&o, NULL);
    CHECK_EQ(etr_vkn_prebig_stat("op_twins"), tw0 + 1); CHECK_EQ(etr_vkn_prebig_stat("op_ind_tw"), 1);
    // sampling 1 in 4
    etr_vkn_prebig_test_reset(1, 4, 64); int n = 0; for (int k = 0; k < 40; k++) n += etr_vkn_prebig_sample(13);
    CHECK_EQ(n, 10);
    etr_vkn_prebig_test_reset(0, 1, 64); CHECK_EQ(etr_vkn_prebig_sample(5), 0);
    d = mk(5, 50, 0x5000, W_LEQ_WRITE, 0); etr_vkn_prebig_note(&d, NULL); CHECK_EQ(etr_vkn_prebig_stat("pre_draws"), 0);   // off: nothing
}


// ---- a fake compute cull (the weak references of hle_etr_vkn_prebig.c resolve to these): VS kind 1 for key 0x77, positions RGBA32F
// whose x, y ARE the screen coordinates; z < 0 = across the camera plane (out-code bit 64); x < -1000 = outside the frustum
int etr_vkn_ncull_vs_kind(uint64_t k) { return k == 0x77 ? 1 : 0; }
int etr_vkn_ncull_vs_rows(int kind, const uint16_t (**rows)[2]) { (void)kind; if (rows) *rows = NULL; return 2; }
int etr_vkn_ncull_vs_ek(int kind) { (void)kind; return 1; }
int etr_vkn_ncull_block_rows(int kind) { (void)kind; return 1; }
int etr_vkn_ncull_block(int kind, const float *rows, float *block) { (void)kind; (void)rows; memset(block, 0, 16); return 1; }
uint32_t etr_vkn_ncull_fmt_code(VkFormat f) { (void)f; return ETR_NC_F_RGBA32F; }
uint32_t etr_vkn_ncull_fmt_bytes(uint32_t c) { (void)c; return 16; }
uint32_t etr_vkn_ncull_stride_word(uint32_t stride, uint64_t vb, uint32_t off, uint32_t fb) { (void)off; (void)fb; return stride | (uint32_t)(vb / stride) << 8; }
void etr_vkn_ncull_ref_fetch(const uint8_t *a, uint32_t fmt, float out[4]) { (void)fmt; memcpy(out, a, 16); }
int etr_vkn_ncull_kern_classify(int ek, const float *block, const float a[3][4], const int v[3], uint32_t word, uint32_t tests, etr_vkn_ncull_dbg *d) {
    (void)ek; (void)block; (void)v; (void)word; (void)tests; int out = 1;
    for (int k = 0; k < 3; k++) { d->xy[2 * k] = a[k][0]; d->xy[2 * k + 1] = a[k][1]; d->oc[k] = a[k][2] < 0 ? 64 : 0; if (a[k][0] > -1000) out = 0; }
    return out ? ETR_NC_T_FRUSTUM : ETR_NC_T_VISIBLE;
}
static float g_vtx[300][4]; static uint16_t g_idx[300];
// [5.9 2.12] the walk's draw map (hle_etr_vkn_tpp.c, absent here): this mesh is LOD2
int etr_vkn_tpp_level_of(uint64_t ib, uint32_t count) { return ib == 0x7000 && count == 300 ? 2 : -1; }   // (run_screen: the draw at 0x7000)
static void run_screen(void) {
    etr_vkn_prebig_test_reset(1, 1, 64); etr_vkn_prebig_test_frame(500);
    for (int t = 0; t < 100; t++) {   // 100 right triangles, legs 10 px: 50 px each, 5000 px in all
        const float x = (float)(10 * (t % 10)) + 100, y = (float)(10 * (t / 10)) + 100;
        const float p[3][2] = {{x, y}, {x + 10, y}, {x, y + 10}};
        for (int k = 0; k < 3; k++) { g_vtx[3 * t + k][0] = p[k][0]; g_vtx[3 * t + k][1] = p[k][1]; g_vtx[3 * t + k][2] = 0.5f; g_vtx[3 * t + k][3] = 1; g_idx[3 * t + k] = (uint16_t)(3 * t + k); }
    }
    float rows[8] = {0};
    etr_vkn_ncull_in in; memset(&in, 0, sizeof in);
    in.vs_key = 0x77; in.ib = (uint64_t)(uintptr_t)g_idx; in.isz = 2; in.count = 300; in.stride = 16; in.vb.addr = (uint64_t)(uintptr_t)g_vtx; in.vb.size = sizeof g_vtx;
    in.rows = rows; in.nrows = 2; in.nvn_fmt = 0;
    etr_vkn_prebig_draw d = mk(5, 300, 0x7000, W_LEQ_WRITE, 0); d.sampled = 1;
    etr_vkn_prebig_note(&d, &in);
    CHECK_EQ(etr_vkn_prebig_stat("nodata"), 0); CHECK_EQ(etr_vkn_prebig_stat("pc5"), 1);   // 5000 px: < 16K
    NEAR((double)etr_vkn_prebig_stat("px16") / 16.0, 5000.0, 2.0);
    // [5.9 2.12] 100 triangles, 5000 px: 50 px a triangle (class < 64), mapped to LOD2
    CHECK_EQ(etr_vkn_prebig_stat("tpp_tri"), 100); CHECK_EQ(etr_vkn_prebig_stat("tpp_lv2"), 100); CHECK_EQ(etr_vkn_prebig_stat("tpp_pc4"), 100);
    // the viewport cuts it: a viewport of the left half of the mesh (x < 150) -> 2500 px
    d.vp[2] = 150; etr_vkn_prebig_note(&d, &in); CHECK_EQ(etr_vkn_prebig_stat("pc4"), 1);
    // one vertex across the camera plane: near = the top class
    g_vtx[0][2] = -1; d.vp[2] = 1280; etr_vkn_prebig_note(&d, &in); CHECK_EQ(etr_vkn_prebig_stat("pc6"), 1); g_vtx[0][2] = 0.5f;
    // all outside the frustum: 0 px
    for (int i = 0; i < 300; i++) g_vtx[i][0] -= 5000;
    etr_vkn_prebig_note(&d, &in); CHECK_EQ(etr_vkn_prebig_stat("pc0"), 1);
    CHECK_EQ(etr_vkn_prebig_stat("tpp_pc0"), 100); CHECK_EQ(etr_vkn_prebig_stat("tpp_pc6"), 100); CHECK_EQ(etr_vkn_prebig_stat("tpp_lv2"), 400);   // [5.9] 0 px; near
    etr_vkn_prebig_census();
    for (int i = 0; i < 300; i++) g_vtx[i][0] += 5000;
    // an index past the bound range: no data
    in.vb.size = 16 * 100; etr_vkn_prebig_note(&d, &in); CHECK_EQ(etr_vkn_prebig_stat("nodata"), 1);
    // another vertex shader: no data
    in.vb.size = sizeof g_vtx; in.vs_key = 0x78; etr_vkn_prebig_note(&d, &in); CHECK_EQ(etr_vkn_prebig_stat("nodata"), 2);
}

static void *th_pre(void *a) {
    const int ctx = (int)(intptr_t)a;
    for (int k = 0; k < 20000; k++) {
        etr_vkn_prebig_draw d = mk(ctx, (uint32_t)(3 * (1 + k % 2000)), 0x100000 + 0x40 * (uint64_t)(k % 3000), W_LEQ_WRITE, (uint32_t)(1 + k));
        d.sampled = (uint8_t)etr_vkn_prebig_sample(ctx);
        etr_vkn_prebig_note(&d, NULL);
    }
    return NULL;
}
static void *th_op(void *a) {
    const int ctx = (int)(intptr_t)a;
    for (int k = 0; k < 20000; k++) { etr_vkn_prebig_draw d = mk(ctx, (uint32_t)(3 * (1 + k % 2000)), 0x100000 + 0x40 * (uint64_t)(k % 3000), W_EQ_NOWRITE, 0); etr_vkn_prebig_note(&d, NULL); }
    return NULL;
}
static void run_threads(void) {
    etr_vkn_prebig_test_reset(1, 8, 64); etr_vkn_prebig_test_frame(200);
    pthread_t t[6]; const int ctx[6] = {5, 13, 14, 15, 7, 17};
    for (int i = 0; i < 6; i++) pthread_create(&t[i], NULL, i < 4 ? th_pre : th_op, (void *)(intptr_t)ctx[i]);
    for (int i = 0; i < 6; i++) pthread_join(t[i], NULL);
    CHECK_EQ(etr_vkn_prebig_stat("pre_draws"), 80000); CHECK_EQ(etr_vkn_prebig_stat("op_draws"), 40000);
    CHECK_EQ(etr_vkn_prebig_stat("sampled"), 10000);
    CHECK(etr_vkn_prebig_stat("op_twins") > 0); CHECK_EQ(etr_vkn_prebig_stat("op_twins") + etr_vkn_prebig_stat("op_notw"), 40000);   // (the OPAQUE threads may run ahead of the pre-pass)
    etr_vkn_prebig_test_frame(300);
    etr_vkn_prebig_census();
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    run_pure(); run_note(); run_screen(); run_threads();
    printf("etr_vkn_prebig_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
