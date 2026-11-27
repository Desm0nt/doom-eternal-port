// [ETERNAL route B 1.5 27.11] Host test of the present's plan (dm/gfx/vkn/vkn_present_plan.h, DM_VK_NATIVE_PRESENT_DIRECT): the content
// rectangle is the old presenter's arithmetic, =0 is the old way (full clear when there are bars, blit), =1 clears the bars once per
// swapchain image (until the rectangle moves, the swapchain is made again or the periodic refresh), copies at 1:1 with the same format,
// and - on a model swapchain whose images lose their texels when taken from UNDEFINED - every presented buffer equals the old path's.
#include "../vkn_present_plan.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static int g_checks, g_fail;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

enum { F_RGBA8 = 37, F_BGRA8 = 44, F_SRGB = 43 };

// the old presenter (android/vulkan_present.cpp before 1.5), verbatim arithmetic
static void old_rect(int w, int h, uint32_t ew, uint32_t eh, int *dx, int *dy, int *dw, int *dh, int *bars) {
    double sx = (double)ew / w, sy = (double)eh / h, scale = sx < sy ? sx : sy;
    int a = (int)(w * scale), b = (int)(h * scale);
    *dw = a < 1 ? 1 : a; *dh = b < 1 ? 1 : b; *dx = ((int)ew - *dw) / 2; *dy = ((int)eh - *dh) / 2;
    *bars = *dx || *dy || *dw != (int)ew || *dh != (int)eh;
}

static void test_rect_sweep(void) {
    static const uint32_t ext[][2] = {{1600, 720}, {1280, 720}, {2400, 1080}, {2712, 1220}, {1920, 1080}, {720, 1280}, {1, 1}, {3200, 1440}, {1280, 800}};
    static const int src[][2] = {{1280, 720}, {1920, 1080}, {960, 540}, {1280, 800}, {640, 360}, {1, 1}, {1281, 721}};
    int n = 0;
    for (unsigned e = 0; e < sizeof ext / sizeof ext[0]; e++)
        for (unsigned s = 0; s < sizeof src / sizeof src[0]; s++)
            for (int direct = 0; direct < 2; direct++) {
                const vkn_pp_in in = {src[s][0], src[s][1], ext[e][0], ext[e][1], F_RGBA8, F_RGBA8, direct};
                vkn_pp_out o; vkn_pp_plan(&in, NULL, 0, &o);
                int dx, dy, dw, dh, bars; old_rect(src[s][0], src[s][1], ext[e][0], ext[e][1], &dx, &dy, &dw, &dh, &bars);
                CHECK(o.dx == dx && o.dy == dy && o.dw == dw && o.dh == dh && o.bars == bars);
                if (!direct) CHECK(o.clear == bars && !o.copy && o.from == VKN_PP_FROM_UNDEFINED);   // =0: the old way exactly
                else {
                    CHECK(o.copy == (dw == src[s][0] && dh == src[s][1]));   // 1:1 only
                    CHECK(o.clear == bars);                                    // nothing known: like the old way
                    CHECK(o.from == VKN_PP_FROM_UNDEFINED);
                }
                n++;
            }
    printf("rect sweep: %d cases\n", n);
}

static void test_once_per_image(void) {
    vkn_pp_state s; memset(&s, 0, sizeof s); vkn_pp_reset(&s, 3);
    const vkn_pp_in in = {1280, 720, 1600, 720, F_RGBA8, F_RGBA8, 1};
    vkn_pp_out o;
    for (uint32_t i = 0; i < 3; i++) {   // first use of every image: a clear from UNDEFINED, the copy
        vkn_pp_plan(&in, &s, i, &o);
        CHECK(o.dx == 160 && o.dy == 0 && o.dw == 1280 && o.dh == 720 && o.bars);
        CHECK(o.clear && o.copy && o.from == VKN_PP_FROM_UNDEFINED);
        vkn_pp_done(&s, i, &o, 1);
    }
    for (int round = 0; round < 10; round++) for (uint32_t i = 0; i < 3; i++) {   // after it: no clear, kept from PRESENT_SRC
        vkn_pp_plan(&in, &s, i, &o);
        CHECK(!o.clear && o.copy && o.from == VKN_PP_FROM_PRESENT);
        vkn_pp_done(&s, i, &o, 1);
    }
    CHECK(s.presents == 33 && s.clears == 3 && s.clears_skipped == 30 && s.copies == 33 && s.blits == 0);
    // the rectangle moves (a new crop): every image clears once more
    const vkn_pp_in in2 = {1200, 720, 1600, 720, F_RGBA8, F_RGBA8, 1};
    vkn_pp_plan(&in2, &s, 1, &o); CHECK(o.clear && o.from == VKN_PP_FROM_UNDEFINED && o.dx == 200); vkn_pp_done(&s, 1, &o, 1);
    vkn_pp_plan(&in2, &s, 1, &o); CHECK(!o.clear && o.from == VKN_PP_FROM_PRESENT);
    vkn_pp_plan(&in2, &s, 0, &o); CHECK(o.clear);   // image 0 still holds the old rectangle's bars
    // a new swapchain: nothing known (the census runs on)
    vkn_pp_reset(&s, 3);
    vkn_pp_plan(&in2, &s, 1, &o); CHECK(o.clear && o.from == VKN_PP_FROM_UNDEFINED);
    CHECK(s.presents == 34);
    // a failed submit: forget
    vkn_pp_done(&s, 1, &o, 1); vkn_pp_plan(&in2, &s, 1, &o); CHECK(!o.clear);
    vkn_pp_forget(&s); vkn_pp_plan(&in2, &s, 1, &o); CHECK(o.clear && o.from == VKN_PP_FROM_UNDEFINED);
    // more images than the state holds: always the old clear (copy still allowed)
    vkn_pp_reset(&s, 12);
    for (int k = 0; k < 3; k++) { vkn_pp_plan(&in, &s, 9, &o); CHECK(o.clear && o.copy && o.from == VKN_PP_FROM_UNDEFINED); vkn_pp_done(&s, 9, &o, 1); }
    // =0 presents do not touch the state
    vkn_pp_reset(&s, 3);
    const vkn_pp_in off = {1280, 720, 1600, 720, F_RGBA8, F_RGBA8, 0};
    const uint64_t p0 = s.presents;
    for (int k = 0; k < 5; k++) { vkn_pp_plan(&off, &s, 0, &o); CHECK(o.clear && !o.copy && o.from == VKN_PP_FROM_UNDEFINED); vkn_pp_done(&s, 0, &o, 0); }
    CHECK(s.presents == p0 && !s.presented[0]);
}

static void test_copy_rules(void) {
    vkn_pp_out o;
    vkn_pp_in in = {1280, 720, 1600, 720, F_RGBA8, F_BGRA8, 1};   // the blit swizzles; a copy would not
    vkn_pp_plan(&in, NULL, 0, &o); CHECK(!o.copy);
    in.src_fmt = F_SRGB; in.dst_fmt = F_RGBA8; vkn_pp_plan(&in, NULL, 0, &o); CHECK(!o.copy);   // the blit converts sRGB
    in.src_fmt = 0; in.dst_fmt = F_RGBA8; vkn_pp_plan(&in, NULL, 0, &o); CHECK(!o.copy);         // (the RCAS stage: no copy)
    in.src_fmt = F_RGBA8; in.ext_w = 2400; in.ext_h = 1080; vkn_pp_plan(&in, NULL, 0, &o); CHECK(!o.copy && o.dw == 1920 && o.dh == 1080);   // a stretch: blit
    in.ext_w = 1280; in.ext_h = 720; vkn_pp_plan(&in, NULL, 0, &o); CHECK(o.copy && !o.bars && !o.clear && o.from == VKN_PP_FROM_UNDEFINED);   // no bars: nothing to keep
}

static void test_refresh(void) {
    vkn_pp_state s; memset(&s, 0, sizeof s); vkn_pp_reset(&s, 3);
    const vkn_pp_in in = {1280, 720, 1600, 720, F_RGBA8, F_RGBA8, 1};
    vkn_pp_out o; uint64_t clears = 0;
    for (uint32_t k = 0; k < 4 * VKN_PP_REFRESH; k++) { const uint32_t i = k % 3; vkn_pp_plan(&in, &s, i, &o); clears += (uint64_t)o.clear; vkn_pp_done(&s, i, &o, 1); }
    CHECK(s.refreshes == 4);
    CHECK(clears == 3 + 3 * 3 || clears == 3 + 3 * 4);   // the first use of each image + each refresh once per image (the last may not have come round yet)
    printf("refresh: %llu clears in %u presents\n", (unsigned long long)clears, 4 * VKN_PP_REFRESH);
}

// A model swapchain: images taken from UNDEFINED lose their texels (garbage), from PRESENT keep them. Each present's buffer must equal
// what the old path makes (black bars + the source at the rectangle) - for random frames, image orders, crops and swapchain rebuilds.
enum { EW = 20, EH = 9, NIMG = 3 };
static uint32_t g_img[NIMG][EH][EW];
static uint32_t rnd(uint32_t *s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }
static void present_model(int direct, vkn_pp_state *s, uint32_t idx, int w, int h, uint32_t frame, uint32_t *seed, int *bad) {
    const vkn_pp_in in = {w, h, EW, EH, F_RGBA8, F_RGBA8, direct};
    vkn_pp_out o; vkn_pp_plan(&in, s, idx, &o);
    if (o.from == VKN_PP_FROM_UNDEFINED) for (int y = 0; y < EH; y++) for (int x = 0; x < EW; x++) g_img[idx][y][x] = rnd(seed) | 1;   // discarded
    if (o.clear) memset(g_img[idx], 0, sizeof g_img[idx]);
    for (int y = 0; y < o.dh; y++) for (int x = 0; x < o.dw; x++) {   // copy or NEAREST blit (the same at 1:1)
        const int sx = (int)((x + 0.5) * w / o.dw), sy = (int)((y + 0.5) * h / o.dh);
        g_img[idx][o.dy + y][o.dx + x] = frame * 7919u + (uint32_t)(sy * 131 + sx) + 2;
    }
    vkn_pp_done(s, idx, &o, direct);
    for (int y = 0; y < EH; y++) for (int x = 0; x < EW; x++) {
        const int in_r = x >= o.dx && x < o.dx + o.dw && y >= o.dy && y < o.dy + o.dh;
        uint32_t want = 0;
        if (in_r) { const int sx = (int)((x - o.dx + 0.5) * w / o.dw), sy = (int)((y - o.dy + 0.5) * h / o.dh); want = frame * 7919u + (uint32_t)(sy * 131 + sx) + 2; }
        if (g_img[idx][y][x] != want) (*bad)++;
    }
}
static void test_model(void) {
    for (int direct = 0; direct < 2; direct++) {
        vkn_pp_state s; memset(&s, 0, sizeof s); vkn_pp_reset(&s, NIMG);
        uint32_t seed = 12345u + (uint32_t)direct, ord = 777u; int bad = 0; int w = 16, h = 9;
        for (uint32_t f = 1; f <= 6000; f++) {
            if (rnd(&ord) % 500 == 0) { static const int ws[] = {16, 14, 18, 20, 12}; w = ws[rnd(&ord) % 5]; h = rnd(&ord) % 3 == 0 ? 8 : 9; }   // a crop change
            if (rnd(&ord) % 1500 == 0) vkn_pp_reset(&s, NIMG);   // a swapchain rebuild
            const uint32_t idx = rnd(&ord) % 4 == 0 ? (f * 2) % NIMG : f % NIMG;   // mostly round robin, sometimes out of order
            present_model(direct, &s, idx, w, h, f, &seed, &bad);
        }
        CHECK(bad == 0);
        printf("model direct=%d: 6000 presents, wrong texels %d; clears %llu, skipped %llu, copies %llu, blits %llu\n", direct, bad,
               (unsigned long long)s.clears, (unsigned long long)s.clears_skipped, (unsigned long long)s.copies, (unsigned long long)s.blits);
        if (direct) CHECK(s.clears_skipped > 10 * s.clears);
    }
}

int main(void) {
    test_rect_sweep();
    test_once_per_image();
    test_copy_rules();
    test_refresh();
    test_model();
    printf("vkn_present_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
