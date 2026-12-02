// [ETERNAL route B 5.4г 1.12] Host test of vkn_hiz (the two-phase pre-pass: the depth pyramid and the box test), dm/gfx/vkn/vkn_hiz.h.
// (1) THE MODEL AGAINST THE PIXELS: random depth buffers (occluder rectangles at random depths over a far background, sizes not multiples of
//     16), random cameras (a reverse-Z infinite projection, and the LESS class: the flip), the port's two viewport kinds (positive height, the
//     flipped NVN one), random boxes. Oracle in double precision: a box CAN be seen when a pixel whose centre its projected rectangle covers
//     (+ half a pixel of jitter on each side) holds a depth (d', 1 - d for the flip) not farther than the box's nearest corner + one D24 step.
//     vkn_hiz_model_test (the shader's arithmetic) must never say hidden then: FALSE CULLS 0 - and it must hide most of what the oracle
//     hides (the census line: the share). Plus edge cases: a box exactly at the occluder's depth, one D24 step in front / behind, half off the
//     screen, behind the camera, crossing the near plane, a huge one (level 1, then "too big").
// (2) THE RECORDING on the mock Vulkan (tests/vkn_mock_vk.h): a boundary (barriers, the two pyramid dispatches, the indirect test dispatch,
//     the push constants), runs of 5 / 1 / 70 commands (the third crosses the 64-thread chunks), the region's words (headers, run list,
//     entries, commands), the draws: through vkCmdDrawIndexedIndirectCountKHR at the compacted place with the extension, the commands
//     whole without it / in verify; then the GPU played by the C model on a depth image: the counts and the compacted commands are exactly
//     the visible ones in order; no room -> refused and the slot grown at its next begin; the check dispatch at the end of a verified
//     recording. The mock's validator replays every submit.
// Ends with "vkn_hiz_test: N checks passed" (exit 0). Build + run: tests/vkn_host_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vkn_mock_vk.h"
#include "../vkn.h"
#include "../vkn_mt.h"
#include "../vkn_hiz.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); g_checks++; \
    if (a_ != b_) { g_fails++; printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); } } while (0)
int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; return 0;
}
// the core's door to the "в" flags (vkn_vis.c in the port): the test hands its own buffer
static VkBuffer g_flagbuf;
VkBuffer vkn_vis_flag_buffer(void) { return g_flagbuf; }
// the mock lacks these: logged as an indexed draw of no indices (buffer a[3], offset off[0], u[1] commands, u[5] stride) / a dispatch (u[7] 1)
static int g_ind, g_cnt; static VkDeviceSize g_cnt_off, g_cnt_cof; static uint32_t g_cnt_max;
void vkCmdDrawIndexedIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, uint32_t n, uint32_t stride) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdDrawIndexedIndirect", MK_E_DRAW_IDX); e->u[0] = 0; e->u[1] = n; e->a[3] = MK_H(b); e->off[0] = off; e->u[5] = stride;
    if (!mk_find(MK_H(b), MK_BUFFER)) mk_err("vkCmdDrawIndexedIndirect: dead buffer");
    g_ind++; pthread_mutex_unlock(&mk_mu);
}
void vkCmdDispatchIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdDispatchIndirect", MK_E_DISPATCH); e->a[3] = MK_H(b); e->off[0] = off; e->u[7] = 1;
    if (!mk_find(MK_H(b), MK_BUFFER)) mk_err("vkCmdDispatchIndirect: dead buffer");
    pthread_mutex_unlock(&mk_mu);
}
static void VKAPI_CALL t_dic(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer cbuf, VkDeviceSize co, uint32_t max, uint32_t stride) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdDrawIndexedIndirectCountKHR", MK_E_DRAW_IDX); e->u[0] = 0; e->u[1] = max; e->a[3] = MK_H(b); e->off[0] = o; e->u[5] = stride;
    if (!mk_find(MK_H(b), MK_BUFFER) || !mk_find(MK_H(cbuf), MK_BUFFER)) mk_err("vkCmdDrawIndexedIndirectCountKHR: dead buffer");
    g_cnt++; g_cnt_off = o; g_cnt_cof = co; g_cnt_max = max; pthread_mutex_unlock(&mk_mu);
}

// ---------------------------------------------------------------- scenes
static uint64_t g_rng = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return (uint32_t)(g_rng >> 11); }
static double frand(double a, double b) { return a + (b - a) * (double)(rnd() & 0xffffff) / 16777216.0; }
// row-major 4x4: a = b x c
static void mul4(double *a, const double *b, const double *c) { double t[16]; for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { double s = 0; for (int k = 0; k < 4; k++) s += b[4 * i + k] * c[4 * k + j]; t[4 * i + j] = s; } memcpy(a, t, sizeof t); }
// the view's matrix: a camera at a random place and orientation looking down its -z; reverse Z (z_clip = n, w = -z_view: d = n / dist) or,
// flip, the LESS class (z_clip = -z_view - n: d = 1 - n / dist)
static void camera(double *M, int flip, double aspect) {
    const double yaw = frand(-3.1, 3.1), pitch = frand(-0.8, 0.8), n = frand(0.05, 2.0), f = 1.0 / tan(frand(0.4, 1.1) / 2);
    const double cy = cos(yaw), sy = sin(yaw), cp = cos(pitch), sp = sin(pitch);
    const double R[16] = {cy, 0, -sy, 0, sy * sp, cp, cy * sp, 0, sy * cp, -sp, cy * cp, 0, 0, 0, 0, 1};   // (rows: the camera's axes)
    const double tx = frand(-50, 50), ty = frand(-50, 50), tz = frand(-50, 50);
    const double T[16] = {1, 0, 0, -tx, 0, 1, 0, -ty, 0, 0, 1, -tz, 0, 0, 0, 1};
    const double P[16] = {f / aspect, 0, 0, 0, 0, f, 0, 0, 0, 0, flip ? -1 : 0, flip ? -n : n, 0, 0, -1, 0};
    double V[16]; mul4(V, R, T); mul4(M, P, V);
}
enum { MAXW = 1280, MAXH = 720 };
static float g_dep[MAXW * MAXH], g_pyr[(4096 / 8) * (4096 / 8) + 64 * 64];
// d' (the farthest = 0) per pixel: background 0, k occluder rectangles at random d' - written as the depth image's values (flip: 1 - d')
static void scene(uint32_t w, uint32_t h, int flip, int k) {
    for (uint32_t i = 0; i < w * h; i++) g_dep[i] = flip ? 1.0f : 0.0f;
    for (int q = 0; q < k; q++) {
        const uint32_t x0 = rnd() % w, y0 = rnd() % h, x1 = x0 + 1 + rnd() % (w / 2 + 1), y1 = y0 + 1 + rnd() % (h / 2 + 1);
        const float d = (float)frand(0.0005, 0.9);
        for (uint32_t y = y0; y < y1 && y < h; y++) for (uint32_t x = x0; x < x1 && x < w; x++) { float *p = &g_dep[y * w + x]; const float dp = flip ? 1.0f - *p : *p; if (d > dp) *p = flip ? 1.0f - d : d; }
    }
}
// the oracle: 1 = some pixel the box can reach holds a depth it could pass (or the box cannot be projected); *cov = covered pixels
static int oracle(const float b[6], const double *M, const float vp[4], uint32_t w, uint32_t h, int flip, uint32_t *cov) {
    double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300, dn = -1e300;
    *cov = 0;
    for (int k = 0; k < 8; k++) {
        const double p[4] = {k & 1 ? b[3] : b[0], k & 2 ? b[4] : b[1], k & 4 ? b[5] : b[2], 1};
        double c[4]; for (int i = 0; i < 4; i++) c[i] = M[4 * i] * p[0] + M[4 * i + 1] * p[1] + M[4 * i + 2] * p[2] + M[4 * i + 3] * p[3];
        if (c[3] <= 1e-9) return 1;
        const double nz = c[2] / c[3];
        if (nz < 0 || nz > 1) return 1;
        const double sx = vp[0] + 0.5 * vp[2] * (c[0] / c[3] + 1), sy = vp[1] + 0.5 * vp[3] * (c[1] / c[3] + 1), d = flip ? 1 - nz : nz;
        x0 = fmin(x0, sx); x1 = fmax(x1, sx); y0 = fmin(y0, sy); y1 = fmax(y1, sy); dn = fmax(dn, d);
    }
    x0 -= 0.5; y0 -= 0.5; x1 += 0.5; y1 += 0.5;   // (sub-pixel jitter of the projection)
    long px0 = (long)ceil(x0 - 0.5), px1 = (long)floor(x1 - 0.5), py0 = (long)ceil(y0 - 0.5), py1 = (long)floor(y1 - 0.5);
    px0 = px0 < 0 ? 0 : px0; py0 = py0 < 0 ? 0 : py0; px1 = px1 > (long)w - 1 ? (long)w - 1 : px1; py1 = py1 > (long)h - 1 ? (long)h - 1 : py1;
    int vis = 0;
    for (long y = py0; y <= py1; y++) for (long x = px0; x <= px1; x++) {
        (*cov)++;
        const double st = flip ? 1.0 - g_dep[y * w + x] : g_dep[y * w + x];
        if (st <= dn + 1.0 / 16777215.0) vis = 1;
    }
    return vis;
}
static void view_of(vkn_hiz_view *v, const double *M, uint32_t w, uint32_t h, int flip, int vflip) {
    memset(v, 0, sizeof *v);
    for (int i = 0; i < 16; i++) v->m[i] = (float)M[i];
    if (vflip) { v->vp[0] = 0; v->vp[1] = (float)h; v->vp[2] = (float)w; v->vp[3] = -(float)h; }   // (the port's NVN viewport: vkn_rp_viewport)
    else { v->vp[0] = 0; v->vp[1] = 0; v->vp[2] = (float)w; v->vp[3] = (float)h; }
    v->dr[0] = 0; v->dr[1] = 1; v->flip = flip;
}
// a random box: in front of the camera mostly; a point drawn in clip space at a random pixel and depth, unprojected (the inverse by solving)
static void inv4(double *o, const double *m) {   // Gauss-Jordan
    double a[4][8]; for (int i = 0; i < 4; i++) for (int j = 0; j < 8; j++) a[i][j] = j < 4 ? m[4 * i + j] : (j - 4 == i);
    for (int c = 0; c < 4; c++) {
        int p = c; for (int r = c + 1; r < 4; r++) if (fabs(a[r][c]) > fabs(a[p][c])) p = r;
        for (int j = 0; j < 8; j++) { double t = a[c][j]; a[c][j] = a[p][j]; a[p][j] = t; }
        const double d = a[c][c]; for (int j = 0; j < 8; j++) a[c][j] /= d;
        for (int r = 0; r < 4; r++) if (r != c) { const double f = a[r][c]; for (int j = 0; j < 8; j++) a[r][j] -= f * a[c][j]; }
    }
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) o[4 * i + j] = a[i][j + 4];
}
static void rbox(float b[6], const double *M, const double *Mi, int flip) {
    const double nx = frand(-1.2, 1.2), ny = frand(-1.2, 1.2), d = frand(0.0003, 0.95), nz = flip ? 1 - d : d;
    const double c[4] = {nx, ny, nz, 1};
    double p[4]; for (int i = 0; i < 4; i++) p[i] = Mi[4 * i] * c[0] + Mi[4 * i + 1] * c[1] + Mi[4 * i + 2] * c[2] + Mi[4 * i + 3] * c[3];
    const double q[3] = {p[0] / p[3], p[1] / p[3], p[2] / p[3]}, dist = M[12] * q[0] + M[13] * q[1] + M[14] * q[2] + M[15];   // (its clip w: the distance)
    const double s = dist * ((rnd() & 3) == 0 ? frand(0.001, 0.01) : frand(0.005, 0.2));
    for (int i = 0; i < 3; i++) { const double e = s * frand(0.2, 1.0); b[i] = (float)(q[i] - e); b[3 + i] = (float)(q[i] + e); }
}
static void model_vs_pixels(void) {
    static const uint32_t sz[4][2] = {{64, 48}, {200, 120}, {333, 77}, {1280, 720}};
    uint64_t tests = 0, false_culls = 0, culled = 0, oracle_hidden = 0, why[4] = {0}, both = 0;
    for (int t = 0; t < 360; t++) {
        const uint32_t w = sz[t % 4][0], h = sz[t % 4][1]; const int flip = (t >> 2) & 1, vflip = (t >> 3) & 1;
        scene(w, h, flip, 2 + (int)(rnd() % 12));
        double M[16], Mi[16]; camera(M, flip, (double)w / h); inv4(Mi, M);
        vkn_hiz_view v; view_of(&v, M, w, h, flip, vflip);
        vkn_hiz_model_pyr(g_dep, w, h, flip, g_pyr);
        const int nb = t % 4 == 3 ? 60 : 300;
        for (int k = 0; k < nb; k++) {
            uint32_t e[8]; float b[6]; rbox(b, M, Mi, flip); memcpy(e, b, 24); e[6] = 0; e[7] = VKN_HIZ_F_BOX;
            int wy = 0; const uint32_t mv = vkn_hiz_model_test(e, g_pyr, w, h, &v, &wy);
            uint32_t cov; const int ov = oracle(b, M, v.vp, w, h, flip, &cov);
            tests++; why[wy]++;
            if (!ov) oracle_hidden++;
            if (!mv) { culled++; if (ov) { false_culls++; if (false_culls <= 4) printf("FALSE CULL scene %d box %d (%g %g %g .. %g %g %g) covering %u pixels\n", t, k, b[0], b[1], b[2], b[3], b[4], b[5], cov); } }
            if (!mv && !ov) both++;
        }
    }
    CHECK_EQ(false_culls, 0);
    CHECK(culled > tests / 50);                 // (it does cull)
    CHECK(both * 10 >= oracle_hidden);          // (at least 10 % of what the pixels hide - random rectangles: most boxes near their edges)
    printf("model: %llu boxes on random depth buffers, FALSE CULLS %llu; hidden by the test %llu of %llu the pixels hide (%.1f %%); visible because: no box %llu, "
           "a corner behind / past the planes %llu, too big %llu\n", (unsigned long long)tests, (unsigned long long)false_culls, (unsigned long long)both,
           (unsigned long long)oracle_hidden, oracle_hidden ? 100.0 * (double)both / (double)oracle_hidden : 0.0, (unsigned long long)why[1], (unsigned long long)why[2], (unsigned long long)why[3]);
}
// edge cases on a hand-made scene: a 64 x 48 target, the left half at d' 0.5, the right half 0 (far); a camera at the origin looking down -z
static void edges(void) {
    const uint32_t w = 64, h = 48;
    for (int flip = 0; flip < 2; flip++) {
        for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) { const float dp = x < 32 ? 0.5f : 0.0f; g_dep[y * w + x] = flip ? 1.0f - dp : dp; }
        vkn_hiz_model_pyr(g_dep, w, h, flip, g_pyr);
        const double n = 1.0, f = 1.0, a = (double)w / h;   // (90 degrees: x_ndc = x / -z / a)
        const double M[16] = {f / a, 0, 0, 0, 0, f, 0, 0, 0, 0, flip ? -1 : 0, flip ? -n : n, 0, 0, -1, 0};
        vkn_hiz_view v; view_of(&v, M, w, h, flip, 0);
        // a box covering x_ndc -0.9 .. -0.2 (pixels 3 .. 25: the left half), at distance dist: d' = n / dist (1 - d' for flip)
        uint32_t e[8]; e[6] = 0; e[7] = VKN_HIZ_F_BOX;
        float b[6];
#define BOX(xl, xr, dist0, dist1) do { b[0] = (float)((xl) * a * (dist0)); b[3] = (float)((xr) * a * (dist0)); b[1] = (float)(-0.5 * (dist0)); b[4] = (float)(0.5 * (dist0)); \
                                       b[2] = (float)(-(dist1)); b[5] = (float)(-(dist0)); memcpy(e, b, 24); } while (0)
        BOX(-0.9, -0.2, 4.0, 5.0); CHECK_EQ(vkn_hiz_model_test(e, g_pyr, w, h, &v, NULL), 0);     // d' 0.25 .. 0.2 behind 0.5: hidden
        BOX(-0.9, -0.2, 2.0, 3.0); CHECK_EQ(vkn_hiz_model_test(e, g_pyr, w, h, &v, NULL), 1);     // nearest d' 0.5 = the occluder: can be seen (equal)
        BOX(-0.9, -0.2, 2.0000001, 3.0); CHECK_EQ(vkn_hiz_model_test(e, g_pyr, w, h, &v, NULL), 1);   // a hair behind: within eps - still seen (conservative)
        BOX(-0.9, -0.2, 2.01, 3.0); CHECK_EQ(vkn_hiz_model_test(e, g_pyr, w, h, &v, NULL), 0);    // d' 0.4975: hidden
        BOX(-0.9, 0.1, 4.0, 5.0); CHECK_EQ(vkn_hiz_model_test(e, g_pyr, w, h, &v, NULL), 1);      // reaches the far half: seen
        BOX(-0.9, 0.02, 4.0, 5.0); CHECK_EQ(vkn_hiz_model_test(e, g_pyr, w, h, &v, NULL), 1);     // to x 32.6: pixel 32's centre (the far half): seen
        BOX(-0.9, -0.05, 4.0, 5.0); CHECK_EQ(vkn_hiz_model_test(e, g_pyr, w, h, &v, NULL), 0);    // to x 30.4 (+ the margin: tile 24..31, the near half): hidden
        BOX(-1.5, -0.2, 4.0, 5.0); CHECK_EQ(vkn_hiz_model_test(e, g_pyr, w, h, &v, NULL), 0);     // half off the screen (left), the rest behind: hidden
        BOX(-0.9, -0.2, 0.5, 5.0); CHECK_EQ(vkn_hiz_model_test(e, g_pyr, w, h, &v, NULL), 1);     // crosses the near plane (dist 0.5 < n): seen
        b[2] = 1.0f; memcpy(e, b, 24); CHECK_EQ(vkn_hiz_model_test(e, g_pyr, w, h, &v, NULL), 1); // a corner behind the camera: seen
        BOX(-0.9, -0.2, 4.0, 5.0); e[7] = 0; CHECK_EQ(vkn_hiz_model_test(e, g_pyr, w, h, &v, NULL), 1); e[7] = VKN_HIZ_F_BOX;   // no box flag: seen
        // a huge target: level 1, then too big
        const uint32_t W = 1280, H = 720;
        for (uint32_t i = 0; i < W * H; i++) g_dep[i] = flip ? 0.5f : 0.5f;
        vkn_hiz_model_pyr(g_dep, W, H, flip, g_pyr);
        const double A = (double)W / H; const double M2[16] = {f / A, 0, 0, 0, 0, f, 0, 0, 0, 0, flip ? -1 : 0, flip ? -n : n, 0, 0, -1, 0};
        vkn_hiz_view v2; view_of(&v2, M2, W, H, flip, 1);
        int wy;
        b[0] = (float)(-0.6 * A * 4); b[3] = (float)(0.6 * A * 4); b[1] = -2.4f; b[4] = 2.4f; b[2] = -5; b[5] = -4; memcpy(e, b, 24);   // 768 x 432 px: 96 x 54 level-0 tiles - level 1
        CHECK_EQ(vkn_hiz_model_test(e, g_pyr, W, H, &v2, &wy), 0); CHECK_EQ(wy, 0);
        b[0] = (float)(-3 * A * 4); b[3] = (float)(3 * A * 4); b[1] = -12; b[4] = 12; memcpy(e, b, 24);   // the whole screen: 20 x 12 level-1 tiles <= 256
        CHECK_EQ(vkn_hiz_model_test(e, g_pyr, W, H, &v2, &wy), 0);
#undef BOX
    }
    {   // a 4096 x 4096 target, the whole of it: 64 x 64 level-1 tiles > 256 - too big
        uint32_t e[8] = {0}; const float b[6] = {-100, -100, -6, 100, 100, -5}; memcpy(e, b, 24); e[7] = VKN_HIZ_F_BOX;
        const double M[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0};
        static float pyr[(4096 / 8) * (4096 / 8) + 64 * 64];
        for (size_t i = 0; i < sizeof pyr / sizeof *pyr; i++) pyr[i] = 0.9f;
        vkn_hiz_view v; view_of(&v, M, 4096, 4096, 0, 0); int wy;
        CHECK_EQ(vkn_hiz_model_test(e, pyr, 4096, 4096, &v, &wy), 1); CHECK_EQ(wy, 3);
    }
    printf("edges: equal depth seen, a hair behind seen, 0.5 %% behind hidden, the far half reached seen, off-screen parts clipped, near plane / behind the camera seen, level 1 and too big\n");
}

// ---------------------------------------------------------------- the recording on the mock
static VkCommandBuffer mkcb(void) {
    VkCommandPool p; const VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = 2};
    vkCreateCommandPool(MK_DEV, &pci, NULL, &p);
    VkCommandBuffer cb; const VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = p, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    vkAllocateCommandBuffers(MK_DEV, &ai, &cb);
    return cb;
}
static void begin(VkCommandBuffer cb) { const VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; vkResetCommandBuffer(cb, 0); vkBeginCommandBuffer(cb, &bi); }
static void submit(VkCommandBuffer cb) {
    vkEndCommandBuffer(cb);
    VkFence f; const VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; vkCreateFence(MK_DEV, &fi, NULL, &f);
    const VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    dm_present_queue_lock(); vkQueueSubmit(MK_QUEUE, 1, &si, f); dm_present_queue_unlock();
    vkWaitForFences(MK_DEV, 1, &f, VK_TRUE, UINT64_MAX); vkDestroyFence(MK_DEV, f, NULL);
}
typedef struct { uint64_t barriers, disp, disp_ind, push, draws_ind, draws_cnt; } jsum;
static jsum journal(VkCommandBuffer cb, uint64_t since, float *m_out) {
    jsum s; memset(&s, 0, sizeof s);
    pthread_mutex_lock(&mk_mu);
    for (uint64_t q = since; q < mk_seq; q++) {
        const mk_ev *e = mk_ev_at(q); if (!e || e->cb != cb) continue;
        if (e->op == MK_E_BARRIER) s.barriers++;
        if (e->op == MK_E_DISPATCH) { if (e->u[7]) s.disp_ind++; else s.disp++; }
        if (e->op == MK_E_PUSH) { s.push++; if (m_out && e->u[5] == 128) memcpy(m_out, e->pcx, 16); }
    }
    pthread_mutex_unlock(&mk_mu);
    return s;
}
static void recording(int ext, int verify) {
    mk_validate_on = 1;
    mk_dic_fn = ext ? (PFN_vkVoidFunction)t_dic : NULL;
    vkn_hiz_reset_all();
    vkn_hiz_config(verify ? VKN_HIZ_VERIFY : VKN_HIZ_ON, ext);
    CHECK_EQ(vkn_hiz_ready(), 1);
    const uint32_t W = 200, H = 120;
    VkImage img; const VkImageCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_D32_SFLOAT, .extent = {W, H, 1},
                                                .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                                .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT};
    CHECK_EQ(vkCreateImage(MK_DEV, &ici, NULL, &img), VK_SUCCESS);
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(MK_DEV, img, &mr);
    VkDeviceMemory mem; const VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = 0};
    vkAllocateMemory(MK_DEV, &mai, NULL, &mem); vkBindImageMemory(MK_DEV, img, mem, 0);
    VkImageView view; const VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_D32_SFLOAT,
                                                          .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}};
    CHECK_EQ(vkCreateImageView(MK_DEV, &vci, NULL, &view), VK_SUCCESS);
    vkn_hiz_rec *h = vkn_hiz_rec_new(3);
    VkCommandBuffer cb = mkcb(), dcb = mkcb();   // (dcb: the draws' stand-in buffer - recorded, never submitted: no pass around them here)
    begin(dcb);
    // the scene: d' 0.5 over x < 100, far beyond; a camera at the origin (as edges())
    for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) g_dep[y * W + x] = x < 100 ? 0.5f : 0.0f;
    const double a = (double)W / H, M[16] = {1 / a, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0};
    vkn_hiz_view v; view_of(&v, M, W, H, 0, 1); v.verify = verify;
    for (int f = 0; f < 3; f++) {
        const uint32_t slot = (uint32_t)f & 1;
        begin(cb); vkn_hiz_rec_begin(h, cb, slot);
        if (!f) {   // (the image enters GENERAL - the port's resting layout of a sampled depth at DEPTH_GENERAL=1)
            const VkImageMemoryBarrier ib = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                             .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
                                             .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT};
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
        }
        const uint64_t since = mk_seq;
        g_ind = g_cnt = 0;
        CHECK_EQ(vkn_hiz_boundary(h, view, VK_IMAGE_LAYOUT_GENERAL, W, H, &v), 0);
        CHECK(vkn_hiz_open(h));
        float m0[4] = {0}; const jsum j0 = journal(cb, since, m0);
        CHECK_EQ(j0.barriers, 4); CHECK_EQ(j0.disp, 2); CHECK_EQ(j0.disp_ind, 1); CHECK_EQ(j0.push, 3);
        CHECK(fabsf(m0[0] - (float)(1 / a)) < 1e-6f);   // (the matrix's first row)
        // runs of 5, 1, 70: command j = {count 3, 1, firstIndex j, 0, firstInstance j}; boxes: hidden behind the left half when j % 3 == 0, the far
        // half (seen) when j % 3 == 1, no box when j % 3 == 2
        static const uint32_t rn[3] = {5, 1, 70};
        uint32_t firsts[3], nall = 0; VkBuffer rb[3]; VkDeviceSize ro[3];
        for (int r = 0; r < 3; r++) {
            uint32_t *cmd, first;
            CHECK_EQ(vkn_hiz_take(h, rn[r], &rb[r], &ro[r], &cmd, &first), 0);
            firsts[r] = first; CHECK_EQ(first, nall);
            for (uint32_t k = 0; k < rn[r]; k++) {
                const uint32_t j = first + k; uint32_t *c = cmd + 5 * k; c[0] = 3; c[1] = 1; c[2] = j; c[3] = 0; c[4] = j;
                float b[6]; const double dist = 4.0;
                const double xl = j % 3 == 1 ? 0.2 : -0.9, xr = j % 3 == 1 ? 0.9 : -0.2;
                b[0] = (float)(xl * a * dist); b[3] = (float)(xr * a * dist); b[1] = -2; b[4] = 2; b[2] = -5; b[5] = -4;
                vkn_hiz_box(h, j, j % 3 == 2 ? NULL : b, j + 1000, VKN_HIZ_F_BOX);
            }
            CHECK_EQ(vkn_hiz_draw_run(h, dcb, rb[r], ro[r], rn[r]), 0);
            nall += rn[r];
        }
        CHECK_EQ(vkn_hiz_draw_run(h, dcb, rb[0], ro[0] + 4, 1), -1);   // (not a command's place)
        if (ext && !verify) { CHECK_EQ(g_cnt, 3); CHECK_EQ(g_ind, 0); CHECK_EQ(g_cnt_max, 70); } else { CHECK_EQ(g_cnt, 0); CHECK_EQ(g_ind, 3); }
        vkn_hiz_boundary_done(h);
        CHECK(!vkn_hiz_open(h));
        uint32_t cap; uint32_t *wd = vkn_hiz_test_region(h, slot, &cap);
        CHECK(wd != NULL); if (!wd) break;
        CHECK_EQ(wd[0], 3); CHECK_EQ(wd[1], 1); CHECK_EQ(wd[2], 1); CHECK_EQ(wd[3], 0); CHECK_EQ(wd[4], 3);
        for (int r = 0; r < 3; r++) CHECK_EQ(wd[VKN_HIZ_HDR + r], firsts[r] | rn[r] << 20);
        if (ext && !verify) { CHECK_EQ(g_cnt_off, 4ull * (VKN_HIZ_HDR + 14ull * cap + 5ull * firsts[2])); CHECK_EQ(g_cnt_cof, 4ull * (VKN_HIZ_HDR + 19ull * cap + firsts[2])); }
        // the GPU: the pyramid of the image, the test over the boundary
        vkn_hiz_model_pyr(g_dep, W, H, 0, g_pyr);
        vkn_hiz_model_boundary(wd, cap, 0, g_pyr, W, H, &v, ext && !verify);
        uint32_t hid = 0;
        for (uint32_t j = 0; j < nall; j++) {
            const uint32_t want = j % 3 == 0 ? 0 : 1;
            CHECK_EQ(wd[VKN_HIZ_HDR + 20 * cap + j], want);
            hid += !want;
            if (!verify && !ext) CHECK_EQ(wd[VKN_HIZ_HDR + 9 * cap + 5 * j + 1], want);   // (in place)
            if (verify) CHECK_EQ(wd[VKN_HIZ_HDR + 9 * cap + 5 * j + 1], 1);              // (untouched)
        }
        if (ext && !verify) for (int r = 0; r < 3; r++) {   // the compacted commands: the visible ones in order, their number
            uint32_t q = 0;
            for (uint32_t k = 0; k < rn[r]; k++) { const uint32_t j = firsts[r] + k; if (j % 3 == 0) continue; CHECK_EQ(wd[VKN_HIZ_HDR + 14 * cap + 5 * (firsts[r] + q) + 4], j); q++; }
            CHECK_EQ(wd[VKN_HIZ_HDR + 19 * cap + firsts[r]], q);
        }
        CHECK_EQ(hid, 26);   // (j = 0, 3, .. 75)
        const uint64_t s1 = mk_seq;
        const int rc = vkn_hiz_rec_end(h);
        const jsum j1 = journal(cb, s1, NULL);
        if (verify) { CHECK_EQ(rc, 1); CHECK_EQ(j1.disp, 1); CHECK_EQ(j1.barriers, 2); } else { CHECK_EQ(rc, 0); CHECK_EQ(j1.disp, 0); CHECK_EQ(j1.barriers, 1); }
        submit(cb);
    }
    // no room: a recording that wants more than its slot holds - refused, the slot grows at its next begin
    begin(cb); vkn_hiz_rec_begin(h, cb, 0);
    CHECK_EQ(vkn_hiz_boundary(h, view, VK_IMAGE_LAYOUT_GENERAL, W, H, &v), 0);
    uint32_t cap0; vkn_hiz_test_region(h, 0, &cap0);
    uint32_t taken = 0, refused = 0;
    for (int k = 0; k < 40; k++) { VkBuffer b; VkDeviceSize o; uint32_t *c, f; if (vkn_hiz_take(h, 100, &b, &o, &c, &f)) refused++; else { taken += 100; memset(c, 0, 2000); CHECK_EQ(vkn_hiz_draw_run(h, dcb, b, o, 100), 0); } }
    CHECK(taken <= cap0); CHECK(refused > 0);
    vkn_hiz_rec_end(h); submit(cb);
    begin(cb); vkn_hiz_rec_begin(h, cb, 0);
    uint32_t cap1; vkn_hiz_test_region(h, 0, &cap1);
    CHECK(cap1 > cap0);
    CHECK_EQ(vkn_hiz_boundary(h, view, VK_IMAGE_LAYOUT_GENERAL, W, H, &v), 0);
    { VkBuffer b; VkDeviceSize o; uint32_t *c, f; CHECK_EQ(vkn_hiz_take(h, 100, &b, &o, &c, &f), 0); memset(c, 0, 2000); CHECK_EQ(vkn_hiz_draw_run(h, dcb, b, o, 100), 0); }
    vkn_hiz_rec_end(h); submit(cb);
    // more boundaries than VKN_HIZ_NB in one recording: refused after the last
    begin(cb); vkn_hiz_rec_begin(h, cb, 1);
    int ok = 0; for (int k = 0; k < VKN_HIZ_NB + 2; k++) ok += vkn_hiz_boundary(h, view, VK_IMAGE_LAYOUT_GENERAL, W, H, &v) == 0;
    CHECK_EQ(ok, VKN_HIZ_NB);
    vkn_hiz_rec_end(h); submit(cb);
    vkn_hiz_stats st; vkn_hiz_stats_get(&st);
    CHECK(st.boundaries >= 5 + VKN_HIZ_NB); CHECK(st.noroom > 0); CHECK(st.grown >= 3); CHECK_EQ(st.checks_rec, verify ? 5 : 0);
    printf("recording (ext %d, verify %d): boundaries %llu, runs %llu (%llu commands), no room %llu, grown %llu, check dispatches %llu, refused %llu; cap %u -> %u\n", ext, verify,
           (unsigned long long)st.boundaries, (unsigned long long)st.runs, (unsigned long long)st.cmds, (unsigned long long)st.noroom, (unsigned long long)st.grown,
           (unsigned long long)st.checks_rec, (unsigned long long)st.refused, cap0, cap1);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}
// [5.4д 2.12] THE GROWN REGION (fast63: phase 2 lost). A recording runs out of room; at its slot's next begin the region grows - and the
// driver hands the freed buffer's handle out again (mk_buf_reuse: Turnip's VkBuffer is the address of its object). The boundary's set must
// name the NEW buffer: before 5.4д set_of skipped the buffer bindings for "the same handle", the test read the freed memory and the runs of
// the grown region drew with their count word 0 - the validator now says so at the dispatch (mk_dw.bser). Then the GPU (the C model) runs
// the test over a run of 70 (a third hidden behind the left half, a third seen, a third without a box) and the AUDIT at the slot's next
// begin finds every command drawn or hidden, LOST 0, the count and the compacted commands right; a recording whose test never ran: LOST all.
static void regrow(int ext) {
    mk_validate_on = 1; mk_buf_reuse = 1;
    mk_dic_fn = ext ? (PFN_vkVoidFunction)t_dic : NULL;
    vkn_hiz_reset_all();
    vkn_hiz_config(VKN_HIZ_ON, ext); vkn_hiz_audit_set(1);
    CHECK_EQ(vkn_hiz_ready(), 1);
    const uint32_t W = 200, H = 120;
    VkImage img; const VkImageCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_D32_SFLOAT, .extent = {W, H, 1},
                                                .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                                .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT};
    CHECK_EQ(vkCreateImage(MK_DEV, &ici, NULL, &img), VK_SUCCESS);
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(MK_DEV, img, &mr);
    VkDeviceMemory mem; const VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = 0};
    vkAllocateMemory(MK_DEV, &mai, NULL, &mem); vkBindImageMemory(MK_DEV, img, mem, 0);
    VkImageView view; const VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_D32_SFLOAT,
                                                          .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}};
    CHECK_EQ(vkCreateImageView(MK_DEV, &vci, NULL, &view), VK_SUCCESS);
    vkn_hiz_rec *h = vkn_hiz_rec_new(4);
    VkCommandBuffer cb = mkcb(), dcb = mkcb();
    begin(dcb);
    for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) g_dep[y * W + x] = x < 100 ? 0.5f : 0.0f;
    const double a = (double)W / H, M[16] = {1 / a, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0};
    vkn_hiz_view v; view_of(&v, M, W, H, 0, 1);
    vkn_hiz_stats s0, s1;
    // A (slot 0): runs of 100 until the region is full
    begin(cb); vkn_hiz_rec_begin(h, cb, 0);
    { const VkImageMemoryBarrier ib = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                       .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
                                       .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT};
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &ib); }
    CHECK_EQ(vkn_hiz_boundary(h, view, VK_IMAGE_LAYOUT_GENERAL, W, H, &v), 0);
    VkBuffer bufA = VK_NULL_HANDLE; uint32_t takenA = 0, refused = 0, capA = 0;
    for (int k = 0; k < 40; k++) {
        VkBuffer b; VkDeviceSize o; uint32_t *c, f;
        if (vkn_hiz_take(h, 100, &b, &o, &c, &f)) { refused++; continue; }
        bufA = b; takenA += 100; memset(c, 0, 2000); CHECK_EQ(vkn_hiz_draw_run(h, dcb, b, o, 100), 0);
    }
    vkn_hiz_test_region(h, 0, &capA);
    CHECK(refused > 0); CHECK(takenA > 0);
    vkn_hiz_boundary_done(h); vkn_hiz_rec_end(h); submit(cb);
    // B (slot 0): the region grows - the freed handle again; A audited (its test never ran here: all LOST)
    vkn_hiz_stats_get(&s0);
    begin(cb); vkn_hiz_rec_begin(h, cb, 0);
    vkn_hiz_stats_get(&s1);
    CHECK_EQ(s1.a_recs - s0.a_recs, 1); CHECK_EQ(s1.a_cmds - s0.a_cmds, takenA); CHECK_EQ(s1.a_lost - s0.a_lost, takenA); CHECK_EQ(s1.a_vis - s0.a_vis, 0);
    uint32_t capB = 0; vkn_hiz_test_region(h, 0, &capB);
    CHECK(capB > capA);
    CHECK_EQ(vkn_hiz_boundary(h, view, VK_IMAGE_LAYOUT_GENERAL, W, H, &v), 0);
    const uint32_t n = 70; VkBuffer bufB; VkDeviceSize ro; uint32_t *cmd, first;
    CHECK_EQ(vkn_hiz_take(h, n, &bufB, &ro, &cmd, &first), 0);
    CHECK_EQ(MK_H(bufB), MK_H(bufA));   // (the point of the case: the grown region has the freed one's handle)
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t j = first + k; uint32_t *c = cmd + 5 * k; c[0] = 3; c[1] = 1; c[2] = j; c[3] = 0; c[4] = j;
        const double xl = j % 3 == 1 ? 0.2 : -0.9, xr = j % 3 == 1 ? 0.9 : -0.2; float b[6];
        b[0] = (float)(xl * a * 4.0); b[3] = (float)(xr * a * 4.0); b[1] = -2; b[4] = 2; b[2] = -5; b[5] = -4;
        vkn_hiz_box(h, j, j % 3 == 2 ? NULL : b, j + 1000, VKN_HIZ_F_BOX);
    }
    CHECK_EQ(vkn_hiz_draw_run(h, dcb, bufB, ro, n), 0);
    vkn_hiz_boundary_done(h);
    uint32_t *wd = vkn_hiz_test_region(h, 0, &capB);
    CHECK(wd != NULL);
    if (wd) {   // the GPU: the pyramid, the test of the boundary (its runs: the dispatch size)
        CHECK_EQ(wd[0], 1); CHECK_EQ(wd[4], 1);
        vkn_hiz_model_pyr(g_dep, W, H, 0, g_pyr);
        vkn_hiz_model_boundary(wd, capB, 0, g_pyr, W, H, &v, ext);
    }
    vkn_hiz_rec_end(h);
    const int ve = mk_val_errors;
    submit(cb);   // (the validator replays it: the test dispatch's set must name the live region, not the freed one)
    CHECK_EQ(mk_val_errors, ve);
    // C (slot 0): B audited - every command drawn or hidden
    vkn_hiz_stats_get(&s0);
    begin(cb); vkn_hiz_rec_begin(h, cb, 0);
    vkn_hiz_stats_get(&s1);
    uint32_t want_vis = 0; for (uint32_t k = 0; k < n; k++) want_vis += (first + k) % 3 != 0;
    CHECK_EQ(s1.a_recs - s0.a_recs, 1); CHECK_EQ(s1.a_cmds - s0.a_cmds, n); CHECK_EQ(s1.a_vis - s0.a_vis, want_vis); CHECK_EQ(s1.a_hid - s0.a_hid, n - want_vis);
    CHECK_EQ(s1.a_lost - s0.a_lost, 0); CHECK_EQ(s1.a_cnt_bad - s0.a_cnt_bad, 0); CHECK_EQ(s1.a_out_bad - s0.a_out_bad, 0);
    // a wrong count / compacted command is found (the audit itself): the model's count spoilt in C, audited at D
    CHECK_EQ(vkn_hiz_boundary(h, view, VK_IMAGE_LAYOUT_GENERAL, W, H, &v), 0);
    CHECK_EQ(vkn_hiz_take(h, 6, &bufB, &ro, &cmd, &first), 0);
    for (uint32_t k = 0; k < 6; k++) { uint32_t *c = cmd + 5 * k; c[0] = 3; c[1] = 1; c[2] = k; c[3] = 0; c[4] = k; vkn_hiz_box(h, first + k, NULL, 0, 0); }
    CHECK_EQ(vkn_hiz_draw_run(h, dcb, bufB, ro, 6), 0);
    vkn_hiz_boundary_done(h);
    wd = vkn_hiz_test_region(h, 0, &capB);
    if (wd) { vkn_hiz_model_boundary(wd, capB, 0, g_pyr, W, H, &v, ext); if (ext) wd[VKN_HIZ_HDR + 19 * capB + first] = 5; }
    vkn_hiz_rec_end(h); submit(cb);
    vkn_hiz_stats_get(&s0);
    begin(cb); vkn_hiz_rec_begin(h, cb, 0);
    vkn_hiz_stats_get(&s1);
    CHECK_EQ(s1.a_vis - s0.a_vis, 6); CHECK_EQ(s1.a_lost - s0.a_lost, 0); CHECK_EQ(s1.a_cnt_bad - s0.a_cnt_bad, ext ? 1 : 0);
    vkn_hiz_rec_end(h); submit(cb);
    printf("grown region (ext %d): cap %u -> %u, the freed handle again; audit: A lost %u of %u (its test never ran), B %u drawn + %u hidden of %u, lost 0\n", ext, capA, capB,
           takenA, takenA, want_vis, n - want_vis, n);
    mk_buf_reuse = 0; vkn_hiz_audit_set(8);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}
// [Р14 2.12] THE GAME'S CONVENTIONS (s65: HIDDEN 0 of 2650 a frame). DOOM Eternal hands a FORWARD matrix (its frontend's: z_clip = A w + B,
// near 0, far 1 - the s65 rows: A 1.00001, B -0.06015) while its pre-pass depth buffer is REVERSE (GREATER: near large). The scene: the
// buffer and the oracle in the render's reverse projection (the same near: infinite d = n / dist, or finite d = 1 - d_forward), the test
// handed the forward matrix of the same camera (float rows, the camera up to 3000 from the origin), boxes as model_vs_pixels. Old (the
// matrix as it came): hides ~nothing of what the pixels hide (the bug reproduced); fitted (vkn_hiz_view_fit): FALSE CULLS 0, hides most.
// And the bound's edge: a render near 30 % larger than the frontend's breaks it (false culls - what the device check =2 / SPOT is for).
static void cam2(double *Mf, double *Mr, int inf, double nr_k, double aspect, double *n_out) {
    const double yaw = frand(-3.1, 3.1), pitch = frand(-0.8, 0.8), n = frand(0.05, 2.0), fo = 1.0 / tan(frand(0.4, 1.1) / 2), f = n * frand(2000.0, 1.0e5);
    const double cy = cos(yaw), sy = sin(yaw), cp = cos(pitch), sp = sin(pitch);
    const double R[16] = {cy, 0, -sy, 0, sy * sp, cp, cy * sp, 0, sy * cp, -sp, cy * cp, 0, 0, 0, 0, 1};
    const double tx = frand(-3000, 3000), ty = frand(-300, 300), tz = frand(-3000, 3000);
    const double T[16] = {1, 0, 0, -tx, 0, 1, 0, -ty, 0, 0, 1, -tz, 0, 0, 0, 1};
    const double A = f / (f - n), B = -f * n / (f - n), nr = n * nr_k;   // forward: z_clip = A w + B (w = -z_view)
    const double Pf[16] = {fo / aspect, 0, 0, 0, 0, fo, 0, 0, 0, 0, -A, B, 0, 0, -1, 0};
    const double Ar = -nr / (f - nr), Br = f * nr / (f - nr);                // reverse finite: d = 1 - d_forward (same near, far)
    const double Pr[16] = {fo / aspect, 0, 0, 0, 0, fo, 0, 0, 0, 0, inf ? 0 : -Ar, inf ? nr : Br, 0, 0, -1, 0};
    double V[16]; mul4(V, R, T); mul4(Mf, Pf, V); mul4(Mr, Pr, V);
    if (n_out) *n_out = n;
}
// a box as rbox, its centre's reverse depth log-uniform in [0.0003, 0.5] (the game: s65's boxes mostly far - 98.5 % nearer than d 0.5 in the
// forward convention, i.e. past twice the near plane)
static void rbox_far(float b[6], const double *M, const double *Mi) {
    const double nx = frand(-1.2, 1.2), ny = frand(-1.2, 1.2), d = 0.0003 * pow(0.5 / 0.0003, frand(0.0, 1.0));
    const double c[4] = {nx, ny, d, 1};
    double p[4]; for (int i = 0; i < 4; i++) p[i] = Mi[4 * i] * c[0] + Mi[4 * i + 1] * c[1] + Mi[4 * i + 2] * c[2] + Mi[4 * i + 3] * c[3];
    const double q[3] = {p[0] / p[3], p[1] / p[3], p[2] / p[3]}, dist = M[12] * q[0] + M[13] * q[1] + M[14] * q[2] + M[15];
    const double s = dist * ((rnd() & 3) == 0 ? frand(0.001, 0.01) : frand(0.005, 0.2));
    for (int i = 0; i < 3; i++) { const double e = s * frand(0.2, 1.0); b[i] = (float)(q[i] - e); b[3 + i] = (float)(q[i] + e); }
}
static void game_convention(void) {
    {   // the fit on the s65 rows (the first boundary's line), and its refusals
        vkn_hiz_view v; memset(&v, 0, sizeof v);
        const float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, -1.00001f, -3.89417e-07f, 0, 214.942f, -1, -3.89414e-07f, 0, 215};
        memcpy(v.m, m, sizeof m); v.dr[1] = 1;
        double a, b; CHECK_EQ(vkn_hiz_view_fit(&v, &a, &b), VKN_HIZ_FIT_REV);
        CHECK(fabs(a - 1.00001) < 1e-6); CHECK(b < -0.0600 && b > -0.0603);
        CHECK(v.m[8] == 0 && v.m[9] == 0 && v.m[10] == 0); CHECK(v.m[11] > -b && v.m[11] < -b * 1.01);   // (K = -B (1 + rel): rel 0.2 .. 1 %)
        printf("fit (s65 rows): A %.7g B %.7g -> K %.7g (rel %.2f %%)\n", a, b, v.m[11], 100.0 * (v.m[11] / -b - 1));
        memcpy(v.m, m, sizeof m); v.flip = 1; CHECK_EQ(vkn_hiz_view_fit(&v, NULL, NULL), VKN_HIZ_FIT_SAME); CHECK(v.m[8] == m[8]);   // (forward + LESS: kept)
        const float rv[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0.1f, 0, 0, -1, 0};                                                  // reverse infinite
        memcpy(v.m, rv, sizeof rv); v.flip = 0; CHECK_EQ(vkn_hiz_view_fit(&v, NULL, NULL), VKN_HIZ_FIT_SAME); CHECK(v.m[11] == 0.1f);
        memcpy(v.m, rv, sizeof rv); v.flip = 1; CHECK_EQ(vkn_hiz_view_fit(&v, NULL, NULL), VKN_HIZ_FIT_NO);                           // reverse + LESS
        const float ortho[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -0.01f, 0.5f, 0, 0, 0, 1};
        memcpy(v.m, ortho, sizeof ortho); v.flip = 0; CHECK_EQ(vkn_hiz_view_fit(&v, NULL, NULL), VKN_HIZ_FIT_NO);                    // no w row
        const float skew[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0.3f, 0, -1, -0.1f, 0, 0, -1, 0};
        memcpy(v.m, skew, sizeof skew); CHECK_EQ(vkn_hiz_view_fit(&v, NULL, NULL), VKN_HIZ_FIT_NO);                                  // z not A w
    }
    static const uint32_t sz[3][2] = {{200, 120}, {333, 77}, {1280, 720}};
    // kinds: 0 render infinite (same near), 1 finite (same near / far), 2 infinite with a near 30 % larger than the frontend's
    for (int kind = 0; kind < 3; kind++) {
        uint64_t tests = 0, oh = 0, old_cull = 0, old_fc = 0, new_cull = 0, new_fc = 0, refit = 0;
        for (int t = 0; t < 120; t++) {
            const uint32_t w = sz[t % 3][0], h = sz[t % 3][1];
            scene(w, h, 0, 2 + (int)(rnd() % 12));
            double Mf[16], Mr[16], Mi[16], n; cam2(Mf, Mr, kind != 1, kind == 2 ? 1.3 : 1.0, (double)w / h, &n); inv4(Mi, Mr);
            vkn_hiz_view vo, vf; view_of(&vo, Mf, w, h, 0, t & 1);
            vf = vo; refit += vkn_hiz_view_fit(&vf, NULL, NULL) == VKN_HIZ_FIT_REV;
            vkn_hiz_model_pyr(g_dep, w, h, 0, g_pyr);
            for (int k = 0; k < 200; k++) {
                uint32_t e[8]; float b[6]; if (k & 1) rbox_far(b, Mr, Mi); else rbox(b, Mr, Mi, 0);
                memcpy(e, b, 24); e[6] = 0; e[7] = VKN_HIZ_F_BOX;
                uint32_t cov; const int ov = oracle(b, Mr, vo.vp, w, h, 0, &cov);
                const uint32_t mo = vkn_hiz_model_test(e, g_pyr, w, h, &vo, NULL), mf = vkn_hiz_model_test(e, g_pyr, w, h, &vf, NULL);
                tests++; oh += !ov;
                if (!mo) { old_cull++; old_fc += ov; }
                if (!mf) { new_cull++; new_fc += ov; if (ov && kind < 2 && new_fc <= 4) printf("FALSE CULL (fitted) kind %d scene %d box %d covering %u pixels\n", kind, t, k, cov); }
            }
        }
        printf("game conventions (%s): %llu boxes, the pixels hide %llu; the matrix as it came: hidden %llu (false %llu); fitted (%llu of 120 views remapped): hidden %llu "
               "(%.1f %% of what the pixels hide), FALSE CULLS %llu\n", kind == 0 ? "render infinite, same near" : kind == 1 ? "render finite, same near / far" : "render near 1.3 x the frontend's",
               (unsigned long long)tests, (unsigned long long)oh, (unsigned long long)old_cull, (unsigned long long)old_fc, (unsigned long long)refit,
               (unsigned long long)new_cull, oh ? 100.0 * (double)(new_cull - new_fc) / (double)oh : 0.0, (unsigned long long)new_fc);
        CHECK_EQ(refit, 120);
        CHECK((old_cull - old_fc) * 3 <= new_cull - new_fc);   // (Р14 reproduced: the old path hides little of it - and only boxes near the near
                                                               // plane, where forward d is small: with false culls besides)
        if (kind < 2) { CHECK_EQ(new_fc, 0); CHECK(new_cull * 10 >= oh); }
        else CHECK(new_fc > 0);                 // (the bound's edge: a larger render near is caught only by the check on the device)
    }
}
int main(void) {
    model_vs_pixels();
    edges();
    game_convention();
    VkBuffer fb; const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 4 * 32768, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    vkCreateBuffer(MK_DEV, &bi, NULL, &fb); g_flagbuf = fb;
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(MK_DEV, fb, &r);
    VkDeviceMemory m; const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = 0};
    vkAllocateMemory(MK_DEV, &ai, NULL, &m); vkBindBufferMemory(MK_DEV, fb, m, 0);
    recording(1, 0);
    recording(0, 0);
    recording(1, 1);
    regrow(1);
    regrow(0);
    printf("vkn_hiz_test: %d checks %s\n", g_checks, g_fails ? "FAILED" : "passed");
    if (g_fails) printf("vkn_hiz_test: %d of %d checks FAILED\n", g_fails, g_checks);
    return g_fails ? 1 : 0;
}
