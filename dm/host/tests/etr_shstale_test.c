// [ETERNAL shad 3.12] Host test of dm/host/hle_etr_shstale.c: DM_ETR_SHSTALE / _AB parsing, the rule (expected values written by hand from
// "as often in real time as the Switch's 30 fps, never less; level 0 as the game"), the command line, and the live writer on a fake main
// image (the two idCVar objects by name, the parse / read instruction words, the tables): the game's values seen, the 2-second agreement,
// a console change taken as the new base, a frame-rate change, the A/B flips, another build left alone, objects not constructed yet,
// modes 0 and list (nothing written), long frames (loads) left out of the rate; a reader thread on the tables (TSan).
// Run: dm/host/tests/etr_shstale_test.sh (WSL gcc: plain, ASan + UBSan, TSan).
#include "../hle_etr_shstale.c"
#include <pthread.h>
#include <stdio.h>

module_t g_mod[MAX_MOD]; int g_nmod;
static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
static int eq(const int *a, const int *b, int n) { return !memcmp(a, b, sizeof *a * (size_t)n); }

// ---- the fake image
enum { IMG = 0x7900000 };
static uint8_t *img; static char nm_spot[] = "r_shadowMaxStaleFrames", nm_sun[] = "r_shadowParallelMaxStaleFrames", nm_other[] = "r_shadowLodBias";
static uint8_t vblock[2][0x48];
static void img_make(int construct, int good_code) {
    if (!img) img = calloc(1, IMG);
    memset(img + CV_SPOT, 0, 0x78); memset(img + CV_SUN, 0, 0x78);
    if (construct) {
        *(uint64_t *)(img + CV_SPOT) = (uint64_t)(uintptr_t)vblock[0]; *(uint64_t *)(img + CV_SPOT + 0x30) = (uint64_t)(uintptr_t)nm_spot;
        *(uint64_t *)(img + CV_SUN) = (uint64_t)(uintptr_t)vblock[1]; *(uint64_t *)(img + CV_SUN + 0x30) = (uint64_t)(uintptr_t)nm_sun;
    }
    for (unsigned i = 0; i < sizeof k_code / sizeof *k_code; i++) *(uint32_t *)(img + k_code[i].off) = k_code[i].word;
    if (!good_code) *(uint32_t *)(img + 0x337e200) = 0x91000129u;   // another build: another add
    static const int sp[5] = {0, 0, 1, 2, 2}, su[4] = {0, 0, 1, 2};
    memcpy(img + T_SPOT, sp, sizeof sp); memcpy(img + T_SUN, su, sizeof su);
}
static void tab(int *sp, int *su) { memcpy(sp, img + T_SPOT, 20); memcpy(su, img + T_SUN, 16); }
static void game_parse(const int *sp, const int *su) { memcpy(img + T_SPOT, sp, 20); memcpy(img + T_SUN, su, 16); }   // the game's parse (a console change)
static int64_t T;
static void frames(double fps, double secs) { const int64_t dt = (int64_t)(1e9 / fps); for (int64_t e = T + (int64_t)(secs * 1e9); T < e; T += dt) etr_shstale_tick_at(T, img, IMG); }
static void fresh(const char *mode, const char *ab) {
    if (mode) setenv("DM_ETR_SHSTALE", mode, 1); else unsetenv("DM_ETR_SHSTALE");
    if (ab) setenv("DM_ETR_SHSTALE_AB", ab, 1); else unsetenv("DM_ETR_SHSTALE_AB");
    etr_shstale_test_reset(); T = 1000000000ll;
}

static void test_parse(void) {
    etr_shstale_cfg c;
    etr_shstale_parse(NULL, NULL, &c); CHECK(c.mode == ETR_SHSTALE_PARITY && c.ab_s == 0);
    etr_shstale_parse("", "", &c); CHECK(c.mode == ETR_SHSTALE_PARITY);
    etr_shstale_parse("0", NULL, &c); CHECK(c.mode == ETR_SHSTALE_GAME);
    etr_shstale_parse("1", "10", &c); CHECK(c.mode == ETR_SHSTALE_PARITY && c.ab_s == 10);
    etr_shstale_parse("2", "-3", &c); CHECK(c.mode == ETR_SHSTALE_STRONG && c.ab_s == 0);
    etr_shstale_parse("0,1,2,3,3", NULL, &c);
    { const int s[5] = {0, 1, 2, 3, 3}, u[4] = {0, 0, 1, 2}; CHECK(c.mode == ETR_SHSTALE_LIST && eq(c.spot, s, 5) && eq(c.sun, u, 4)); }
    etr_shstale_parse("0,1,2,3,4:0,2,2,5", NULL, &c);
    { const int s[5] = {0, 1, 2, 3, 4}, u[4] = {0, 2, 2, 5}; CHECK(c.mode == ETR_SHSTALE_LIST && eq(c.spot, s, 5) && eq(c.sun, u, 4)); }
    etr_shstale_parse("0,1,2", NULL, &c); CHECK(c.mode == ETR_SHSTALE_PARITY);              // too short: the default
    etr_shstale_parse("0,1,2,3,3,4", NULL, &c); CHECK(c.mode == ETR_SHSTALE_PARITY);        // too long
    etr_shstale_parse("0,1,2,3,99", NULL, &c); CHECK(c.mode == ETR_SHSTALE_PARITY);         // over 15
    etr_shstale_parse("0,-1,2,3,3", NULL, &c); CHECK(c.mode == ETR_SHSTALE_PARITY);
    etr_shstale_parse("0,1,2,3,3:1,2", NULL, &c); CHECK(c.mode == ETR_SHSTALE_PARITY);      // a bad sun list
    etr_shstale_parse("yes", NULL, &c); CHECK(c.mode == ETR_SHSTALE_PARITY);
}
static void test_rule(void) {
    etr_shstale_cfg c; const int sw[5] = {0, 0, 1, 2, 2}, ssw[4] = {0, 0, 1, 2}; int o[5];
    etr_shstale_parse("1", NULL, &c);
    // Switch: levels 0-1 at 30 Hz, 2 at 15, 3-4 at 10. 45 fps: level 1 every frame (45 >= 30), level 2 every 3rd (15), 3-4 every 4th (11.25)
    etr_shstale_rule(&c, 45.0, sw, sw, 5, o); { const int w[5] = {0, 0, 2, 3, 3}; CHECK(eq(o, w, 5)); }
    etr_shstale_rule(&c, 60.0, sw, sw, 5, o); { const int w[5] = {0, 1, 3, 5, 5}; CHECK(eq(o, w, 5)); }   // 30 / 15 / 10 Hz exactly
    etr_shstale_rule(&c, 30.0, sw, sw, 5, o); CHECK(eq(o, sw, 5));                                          // the Switch's own rate
    etr_shstale_rule(&c, 40.0, sw, sw, 5, o); { const int w[5] = {0, 0, 1, 3, 3}; CHECK(eq(o, w, 5)); }   // 40 / 20 / 10 Hz
    etr_shstale_rule(&c, 44.9, sw, sw, 5, o); { const int w[5] = {0, 0, 1, 3, 3}; CHECK(eq(o, w, 5)); }   // level 2 every 3rd would be 14.97 Hz < 15
    etr_shstale_rule(&c, 20.0, sw, sw, 5, o); CHECK(eq(o, sw, 5));                                          // slower than the Switch: never below the game
    etr_shstale_rule(&c, 0.0, sw, sw, 5, o); CHECK(eq(o, sw, 5));                                           // no rate yet
    etr_shstale_rule(&c, 500.0, sw, sw, 5, o); { const int w[5] = {0, 7, 15, 15, 15}; CHECK(eq(o, w, 5)); }   // 240 at most, 15 frames at most
    { const int b[5] = {0, 0, 5, 5, 5}; etr_shstale_rule(&c, 45.0, b, sw, 5, o); CHECK(eq(o, b, 5)); }    // a staler base (console) stays
    { const int b[5] = {2, 0, 1, 2, 2}; etr_shstale_rule(&c, 240.0, b, sw, 5, o); CHECK(o[0] == 2); }     // level 0: the game's, whatever the rate
    { const int b[5] = {0, 0, 1, 2, 2}; etr_shstale_rule(&c, 240.0, b, sw, 5, o); CHECK(o[0] == 0); }
    etr_shstale_rule(&c, 45.0, ssw, ssw, 4, o); { const int w[4] = {0, 0, 2, 3}; CHECK(eq(o, w, 4)); }     // the sun's cascades alike
    etr_shstale_parse("2", NULL, &c);
    etr_shstale_rule(&c, 45.0, sw, sw, 5, o); { const int w[5] = {0, 1, 3, 4, 4}; CHECK(eq(o, w, 5)); }   // + 1 for levels 1..
    etr_shstale_rule(&c, 0.0, sw, sw, 5, o); CHECK(eq(o, sw, 5));
    etr_shstale_parse("0", NULL, &c);
    etr_shstale_rule(&c, 60.0, sw, sw, 5, o); CHECK(eq(o, sw, 5));
    etr_shstale_parse("0,1,2,3,3", NULL, &c);
    { const int b[5] = {0, 1, 2, 3, 3}; etr_shstale_rule(&c, 60.0, b, sw, 5, o); CHECK(eq(o, b, 5)); }    // a list: as parsed by the game
}
static char argl[16][48]; static int argn;
static void add(const char *s) { if (argn < 16) snprintf(argl[argn++], sizeof argl[0], "%s", s); }
static void test_args(void) {
    argn = 0; unsetenv("DM_ETR_SHSTALE"); etr_shstale_args(add);
    CHECK(argn == 6 && !strcmp(argl[0], "+set") && !strcmp(argl[1], "r_shadowMaxStaleFrames") && !strcmp(argl[2], "0,0,1,2,2"));
    CHECK(!strcmp(argl[3], "+set") && !strcmp(argl[4], "r_shadowParallelMaxStaleFrames") && !strcmp(argl[5], "0,0,1,2"));
    argn = 0; setenv("DM_ETR_SHSTALE", "2", 1); etr_shstale_args(add); CHECK(argn == 6 && !strcmp(argl[2], "0,0,1,2,2") && !strcmp(argl[5], "0,0,1,2"));
    argn = 0; setenv("DM_ETR_SHSTALE", "0,1,2,3,3:0,1,2,3", 1); etr_shstale_args(add); CHECK(argn == 6 && !strcmp(argl[2], "0,1,2,3,3") && !strcmp(argl[5], "0,1,2,3"));
    unsetenv("DM_ETR_SHSTALE");
}
static void test_live(void) {
    int sp[5], su[4]; uint64_t w, r; int on;
    const int g5[5] = {0, 0, 1, 2, 2}, g4[4] = {0, 0, 1, 2}, p45[5] = {0, 0, 2, 3, 3}, p45s[4] = {0, 0, 2, 3}, p62[5] = {0, 1, 3, 5, 5}, p62s[4] = {0, 1, 3, 5};   // (62 fps: 60 itself sits on a step)
    // the default (1): at 45 fps the tables become the Switch-rate ones after the 2-second agreement
    fresh(NULL, NULL); img_make(1, 1);
    frames(45.0, 1.5); tab(sp, su); CHECK(eq(sp, g5, 5) && eq(su, g4, 4));   // (the first answer waits for the second)
    frames(45.0, 2.0); tab(sp, su); CHECK(eq(sp, p45, 5) && eq(su, p45s, 4));
    CHECK(etr_shstale_test_state(NULL, NULL, &on, &w, &r) == 1 && w == 1 && r == 0 && on == 1);
    frames(45.0, 5.0); etr_shstale_test_state(NULL, NULL, NULL, &w, NULL); CHECK(w == 1);   // steady: no more writes
    // a console change (the game's parse over ours) becomes the base: a staler level 1 stays, the rest by the rule
    { const int c5[5] = {0, 2, 1, 1, 1}; game_parse(c5, g4); }
    frames(45.0, 0.1); etr_shstale_test_state(NULL, NULL, NULL, NULL, &r); CHECK(r == 1);
    frames(45.0, 3.0); tab(sp, su); { const int w5[5] = {0, 2, 2, 3, 3}; CHECK(eq(sp, w5, 5) && eq(su, p45s, 4)); }
    // a faster frame rate: farther levels wait more frames (the same real-time rate)
    { game_parse(g5, g4); frames(62.0, 0.1); }   // (back to the game's values: a new base again)
    frames(62.0, 4.0); tab(sp, su); CHECK(eq(sp, p62, 5) && eq(su, p62s, 4));
    // a load (frames of 2 s) does not count as a slow frame rate
    for (int k = 0; k < 3; k++) { T += 2000000000ll; etr_shstale_tick_at(T, img, IMG); }
    frames(62.0, 0.5); tab(sp, su); CHECK(eq(sp, p62, 5));
    // A/B every 10 s: off -> the game's values at once, on -> the rule at once
    fresh("1", "10"); img_make(1, 1);
    frames(45.0, 4.0); tab(sp, su); CHECK(eq(sp, p45, 5));
    frames(45.0, 7.0); tab(sp, su); etr_shstale_test_state(NULL, NULL, &on, NULL, NULL); CHECK(on == 0 && eq(sp, g5, 5) && eq(su, g4, 4));
    frames(45.0, 10.0); tab(sp, su); etr_shstale_test_state(NULL, NULL, &on, NULL, &r); CHECK(on == 1 && eq(sp, p45, 5) && r == 0);
    // STRONG
    fresh("2", NULL); img_make(1, 1); frames(45.0, 4.0); tab(sp, su); { const int w5[5] = {0, 1, 3, 4, 4}; CHECK(eq(sp, w5, 5)); }
    // 0 and a list: nothing written (the game's values / the command line's list stand)
    fresh("0", NULL); img_make(1, 1); frames(60.0, 5.0); tab(sp, su); etr_shstale_test_state(NULL, NULL, NULL, &w, NULL); CHECK(eq(sp, g5, 5) && w == 0);
    fresh("0,1,2,3,3", NULL); img_make(1, 1); { const int l5[5] = {0, 1, 2, 3, 3}; game_parse(l5, g4); frames(60.0, 5.0); tab(sp, su); etr_shstale_test_state(NULL, NULL, NULL, &w, NULL); CHECK(eq(sp, l5, 5) && w == 0); }
    // another build: left alone
    fresh(NULL, NULL); img_make(1, 0); frames(45.0, 5.0); tab(sp, su); CHECK(etr_shstale_test_state(NULL, NULL, NULL, &w, NULL) == -1 && w == 0 && eq(sp, g5, 5));
    fresh(NULL, NULL); img_make(1, 1); *(uint64_t *)(img + CV_SPOT + 0x30) = (uint64_t)(uintptr_t)nm_other;
    frames(45.0, 5.0); tab(sp, su); CHECK(etr_shstale_test_state(NULL, NULL, NULL, &w, NULL) == -1 && w == 0 && eq(sp, g5, 5));
    // objects not constructed yet: waits, then works
    fresh(NULL, NULL); img_make(0, 1); frames(45.0, 3.0); tab(sp, su); CHECK(etr_shstale_test_state(NULL, NULL, NULL, &w, NULL) == 0 && w == 0 && eq(sp, g5, 5));
    img_make(1, 1); frames(45.0, 3.5); tab(sp, su); CHECK(etr_shstale_test_state(NULL, NULL, NULL, &w, NULL) == 1 && w == 1 && eq(sp, p45, 5));
    // no image (no main module): nothing
    fresh(NULL, NULL); etr_shstale_tick_at(T, NULL, 0); CHECK(etr_shstale_test_state(NULL, NULL, NULL, &w, NULL) == 0 && w == 0);
}
// the shadow jobs read the tables while the main thread writes them (TSan: the writer's stores and these loads are atomic)
static _Atomic int g_stop;
static void *reader(void *a) {
    (void)a; long s = 0;
    while (!atomic_load(&g_stop)) for (int k = 0; k < 5; k++) s += __atomic_load_n((const int32_t *)(img + T_SPOT) + k, __ATOMIC_RELAXED);
    return (void *)s;
}
static void test_threads(void) {
    fresh("1", "1"); img_make(1, 1);
    pthread_t th; pthread_create(&th, NULL, reader, NULL);
    frames(45.0, 6.0); frames(60.0, 6.0);
    atomic_store(&g_stop, 1); pthread_join(th, NULL);
    uint64_t w; etr_shstale_test_state(NULL, NULL, NULL, &w, NULL); CHECK(w >= 6);
}
int main(void) {
    test_parse(); test_rule(); test_args(); test_live(); test_threads();
    free(img);
    printf("etr_shstale_test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
