// [ETERNAL wide 3.12] Host test of dm/host/hle_etr_wide.c: the width rule (DM_ETERNAL_ASPECT x screen), r_lodModeWidth (the LOD job's k kept
// at the same vertical FOV - checked against the game's FOV formula), the pool headroom, the instruction words (decoded back), the build check,
// and the patch on a fake main image (both sites, other builds left alone, 16:9 patches nothing, the command line).
// Run: dm/host/tests/etr_wide_test.sh (WSL gcc: plain, ASan + UBSan, TSan).
#define DM_HOST_TEST 1
#include "../hle_etr_wide.c"
#include <stdio.h>

module_t g_mod[MAX_MOD]; int g_nmod;
static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
void etr_wide_test_reset(void);

static unsigned pick(const char *a, int sw, int sh, int *ch, int *bad) { return etr_wide_pick(a, NULL, sw, sh, ch, bad); }
// the game's FOV (main+0x2664fa8): fovX from g_fov (horizontal at 16:9) and the output aspect, clamped to [1, 80]
static double fov_x(double g_fov, double w, double h) {
    const double vf = 2 * atan(tan(g_fov * M_PI / 360) * 0.5625); double a = w / h; if (a < 1) a = 1; if (a > 80) a = 80;
    return 2 * atan(tan(vf / 2) * a);
}
static double fov_y(double g_fov) { return 2 * atan(tan(g_fov * M_PI / 360) * 0.5625); }
static unsigned imm16(uint32_t w) { return (w >> 5) & 0xffff; }

static char *argv_[16]; static int argc_;
static void add(const char *s) { if (argc_ < 16) argv_[argc_++] = strdup(s); }
static void args_clear(void) { for (int i = 0; i < argc_; i++) free(argv_[i]); argc_ = 0; }

int main(void) {
    int ch, bad;
    // ---- the rule
    CHECK(pick("auto", 3200, 1440, &ch, &bad) == 1600 && ch == ETR_WIDE_AUTO && !bad);  // 20:9 (Mi 14 Ultra) -> 1600 x 720
    CHECK(pick("", 2400, 1080, &ch, &bad) == 1280 && ch == ETR_WIDE_169 && !bad);       // [owner 3.12] unset / empty = 16:9 (the default)
    CHECK(pick(NULL, 3200, 1440, &ch, &bad) == 1280 && ch == ETR_WIDE_169 && !bad);
    CHECK(pick("auto", 1440, 3200, &ch, &bad) == 1600);                                   // a view still portrait: the long side
    CHECK(pick("auto", 2340, 1080, &ch, &bad) == 1560);                                   // 19.5:9 -> 1560
    CHECK(pick("auto", 2520, 1080, &ch, &bad) == 1680);                                   // 21:9
    CHECK(pick("auto", 1920, 1080, &ch, &bad) == 1280);                                   // 16:9
    CHECK(pick("auto", 1920, 1040, &ch, &bad) == 1280);                                   // 16:9 minus a bar (within 5 %)
    CHECK(pick("auto", 2048, 1536, &ch, &bad) == 960);                                    // 4:3 tablet
    CHECK(pick("auto", 2560, 1600, &ch, &bad) == 1152);                                   // 16:10
    CHECK(pick("auto", 2184, 1968, &ch, &bad) == 960);                                    // Fold (nearly square): the 4:3 floor
    CHECK(pick("auto", 4000, 1000, &ch, &bad) == 2160);                                   // 4:1: the 3:1 ceiling
    CHECK(pick("auto", 0, 0, &ch, &bad) == 1280 && ch == ETR_WIDE_AUTO);                  // unknown screen: 16:9
    CHECK(pick("16:9", 3200, 1440, &ch, &bad) == 1280 && ch == ETR_WIDE_169);
    CHECK(pick("0", 3200, 1440, &ch, &bad) == 1280 && ch == ETR_WIDE_169);                // =0 = the old behaviour
    CHECK(pick("4:3", 3200, 1440, &ch, &bad) == 960 && ch == ETR_WIDE_FIXED);
    CHECK(pick("21:9", 0, 0, &ch, &bad) == 1680 && ch == ETR_WIDE_FIXED);
    CHECK(pick("16/10", 0, 0, &ch, &bad) == 1152);
    CHECK(pick("1:1", 0, 0, &ch, &bad) == 720);                                           // an explicit ratio may go to 720
    CHECK(pick("1:2", 0, 0, &ch, &bad) == 720);                                           // ... not below
    CHECK(pick("1800", 0, 0, &ch, &bad) == 1800 && ch == ETR_WIDE_FIXED);
    CHECK(pick("1603", 0, 0, &ch, &bad) == 1600);                                         // multiple of 8
    CHECK(pick("9000", 0, 0, &ch, &bad) == 2160);
    CHECK(pick("wide", 3200, 1440, &ch, &bad) == 1600 && bad == 1 && ch == ETR_WIDE_AUTO); // not understood: auto
    CHECK(pick("16:9x", 3200, 1440, &ch, &bad) == 1600 && bad == 1);
    CHECK(etr_wide_pick("auto", "2400x1080", 1920, 1080, &ch, &bad) == 1600);           // DM_GAME_RES as the screen
    for (int sw = 1000; sw <= 4000; sw += 37) for (int sh = 700; sh <= 2000; sh += 53) {
        const unsigned w = pick("auto", sw, sh, &ch, &bad);
        CHECK(w % 8 == 0 && w >= 960 && w <= 2160);
    }
    // ---- LOD: r_lodModeWidth * 0.5 / tan(fovX / 2) at W equals 1920 * 0.5 / tan(fovX / 2) at 1280 (the same vertical FOV); fovY is the same
    for (unsigned w = 960; w <= 2160; w += 8) {
        const double k16 = 1920 * 0.5 / tan(fov_x(90, 1280, 720) / 2), kw = etr_wide_lod_mode_width(w) * 0.5 / tan(fov_x(90, w, 720) / 2);
        CHECK(fabs(kw / k16 - 1) < 1e-3);
    }
    CHECK(etr_wide_lod_mode_width(1280) == 1920 && etr_wide_lod_mode_width(1600) == 2400 && etr_wide_lod_mode_width(960) == 1440);
    CHECK(fabs(fov_x(90, 1280, 720) * 180 / M_PI - 90) < 1e-6 && fabs(fov_x(90, 1600, 720) * 180 / M_PI - 102.68) < 0.01);   // Hor+ at 20:9
    CHECK(fabs(fov_y(90) * 180 / M_PI - 58.72) < 0.01);   // the census's "+0x2c 58.72"
    // ---- pool
    CHECK(etr_wide_pool_add_mb(1280) == 0 && etr_wide_pool_add_mb(960) == 0 && etr_wide_pool_add_mb(1600) == 48 && etr_wide_pool_add_mb(2160) == 144);
    // ---- words: movz x9 / w8 with W, decoded back
    for (unsigned w = 720; w <= 2160; w += 8) {
        const uint32_t a = etr_wide_word(0, w), b = etr_wide_word(1, w);
        CHECK(imm16(a) == w && (a & 0xffe0001fu) == 0xd2800009u && imm16(b) == w && (b & 0xffe0001fu) == 0x52800008u);
    }
    CHECK(etr_wide_word(0, 1280) == 0xd280a009u && etr_wide_word(1, 1280) == 0x5280a008u);   // = the game's own words at 1280
    // ---- the image
    enum { IMG = 0x32b0000 };
    uint8_t *img = calloc(1, IMG);
    for (unsigned i = 0; i < sizeof k_words / sizeof *k_words; i++) memcpy(img + k_words[i].off, &k_words[i].word, 4);
    CHECK(etr_wide_check(img, IMG) == 1);
    CHECK(etr_wide_check(img, 0x32af3f8) == 0);   // too small
    CHECK(etr_wide_check(NULL, IMG) == 0);
    uint8_t *snap = malloc(IMG); memcpy(snap, img, IMG);
    // 20:9 auto (no screen in the test: DM_GAME_RES stands for it)
    setenv("DM_GAME_RES", "3200x1440", 1); setenv("DM_ETERNAL_ASPECT", "auto", 1); unsetenv("DM_ETERNAL_WIDE_LOD"); unsetenv("DM_ETERNAL_WIDE_POOL_MB");
    etr_wide_test_reset();
    dm_etr_wide_patch(img, IMG);
    uint32_t v; memcpy(&v, img + ETR_WIDE_SITE_INIT, 4); CHECK(v == etr_wide_word(0, 1600));
    memcpy(&v, img + ETR_WIDE_SITE_MODE, 4); CHECK(v == etr_wide_word(1, 1600));
    memcpy(&v, img + 0x32af3fc, 4); CHECK(v == 0xf2c05a09u);   // the height's movk stays
    memcpy(&v, img + 0x3293d70, 4); CHECK(v == 0x52805a08u);
    CHECK(dm_etr_wide_patched() == 1 && dm_etr_wide_w() == 1600 && dm_etr_wide_pool_add() == 48);
    { size_t diff = 0; for (size_t i = 0; i < IMG; i++) diff += img[i] != snap[i]; CHECK(diff > 0 && diff <= 8); }   // only the two words
    dm_etr_wide_args(add); CHECK(argc_ == 3 && !strcmp(argv_[1], "r_lodModeWidth") && !strcmp(argv_[2], "2400")); args_clear();
    setenv("DM_ETERNAL_WIDE_LOD", "0", 1); dm_etr_wide_args(add); CHECK(argc_ == 0); unsetenv("DM_ETERNAL_WIDE_LOD");
    setenv("DM_ETERNAL_WIDE_POOL_MB", "100", 1); CHECK(dm_etr_wide_pool_add() == 100); unsetenv("DM_ETERNAL_WIDE_POOL_MB");
    // a second patch over a patched image: the words no longer match -> nothing written, 1280 reported
    etr_wide_test_reset(); dm_etr_wide_patch(img, IMG);
    CHECK(dm_etr_wide_patched() == 0 && dm_etr_wide_w() == 1280);
    // 16:9: nothing patched, no LOD argument, no pool
    memcpy(img, snap, IMG); setenv("DM_ETERNAL_ASPECT", "16:9", 1); etr_wide_test_reset();
    dm_etr_wide_patch(img, IMG); CHECK(!memcmp(img, snap, IMG) && !dm_etr_wide_patched() && dm_etr_wide_pool_add() == 0);
    dm_etr_wide_args(add); CHECK(argc_ == 0);
    // 4:3 on the wide screen: 960, narrower; LOD 1440; no pool
    setenv("DM_ETERNAL_ASPECT", "4:3", 1); etr_wide_test_reset(); dm_etr_wide_patch(img, IMG);
    memcpy(&v, img + ETR_WIDE_SITE_INIT, 4); CHECK(v == etr_wide_word(0, 960) && dm_etr_wide_w() == 960 && dm_etr_wide_pool_add() == 0);
    dm_etr_wide_args(add); CHECK(argc_ == 3 && !strcmp(argv_[2], "1440")); args_clear();
    // another build: one word differs -> nothing written, 1280
    memcpy(img, snap, IMG); *(uint32_t *)(img + 0x3293d74) = 0x52800000u; memcpy(snap, img, IMG);
    setenv("DM_ETERNAL_ASPECT", "auto", 1); etr_wide_test_reset(); dm_etr_wide_patch(img, IMG);
    CHECK(!memcmp(img, snap, IMG) && !dm_etr_wide_patched() && dm_etr_wide_w() == 1280);
    // [owner 3.12] no DM_ETERNAL_ASPECT = 16:9: nothing patched, 1280
    memcpy(img, snap, IMG); unsetenv("DM_ETERNAL_ASPECT"); etr_wide_test_reset(); dm_etr_wide_patch(img, IMG);
    CHECK(!dm_etr_wide_patched() && dm_etr_wide_w() == 1280 && dm_etr_wide_pool_add() == 0);
    free(img); free(snap);
    printf("etr_wide_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
