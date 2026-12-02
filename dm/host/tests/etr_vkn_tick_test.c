// [ETERNAL route B, owner 26.11: no frame cap, game speed by real time] Host test of dm/host/hle_etr_vkn_tick.c on a mock clock.
// The game's frame loop is modelled from its code (main 0xd376d4 / 0xd3a4a4 / 0x1add2bc, transcribed here independently of the file
// under test): one render frame = the adaptive tick (allowHzChange 1) or the held hz with the residual's do-while (allowHzChange 0).
//   range     the command-line range: DM_VK_NATIVE=0 / 2 / paced / DM_VK_NATIVE_REALTIME=0 -> the old 15..60 (clamp 240, byte for byte);
//             =1 uncapped (the default) -> 15..1000; env overrides clamped
//   speed     MaxHz 1000: game time = real time within 0.5 % at 30 / 40 / 45 / 60 / 75 / 90 / 120 / 144 / 240 frames a second (with jitter);
//             MaxHz 60 (the old range) at 75 / 120 frames a second -> 1.25x / 2x: the cause of fast28's speed-up
//   estimate  the census's estimate (etr_vkn_tick_est_step on the game's statics) equals the model's game time within 0.5 %
//   held      allowHzChange 0: the held hz at its own frame rate is real time; held 60 at 120 frames a second is 2x, and the estimate says so
//   census    a fake main image (code words, cvars, tick object, statics): 10 mock seconds at 120 fps -> "[vkn] tick/10s ... speed 1.00x";
//             another build's code -> refused (a plain line), no census
// Build + run: dm/host/tests/etr_vkn_test.sh (plain, ASan, TSan).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include "../hle_etr_vkn_tick.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"

// ---- the game's frame loop (model) ----
typedef struct { uint64_t S, carry, last_t; int64_t residual; int hz; double game_us; uint64_t frames; } game_t;
static void g_adaptive(game_t *g, uint64_t t, int mn, int mx) {   // 0xd3a4a4 + SetGameHz 0x1add2bc + one game frame (0xd37b50 zeroes the residual)
    const uint64_t d = g->S ? t - g->S : 1000000u / (unsigned)mx, lo = 1000000u / (unsigned)mx, hi = 1000000u / (unsigned)mn;
    uint64_t c = lo > d ? lo : d; if (c > hi) c = hi;
    const float usf = (float)c * 0.99996f + (float)g->carry;
    const uint64_t u = (uint64_t)usf;
    g->hz = (int)ceilf(1000000.0f / (float)u);
    g->carry = u - 1000000u / (unsigned)g->hz;
    g->S = t; g->residual = 0; g->last_t = t;
    g->game_us += 999960 / g->hz; g->frames++;
}
static void g_held(game_t *g, uint64_t t) {   // allowHzChange 0: the manager keeps its hz; the residual's do-while (0xd37b74..0xd37c50)
    int64_t d = g->last_t ? (int64_t)(t - g->last_t) : 0; if (d > 50000) d = 50000; if (d < 0) d = 0;
    g->residual += d; g->last_t = t;
    const int64_t f = 999960 / g->hz;
    do { g->game_us += (double)f; g->frames++; g->residual -= f; } while (g->residual >= f);
    if (g->residual < 0) g->residual = 0;   // com_resetResidual 1
}
static uint64_t g_seed = 12345;
static int jit(int amp) { g_seed = g_seed * 6364136223846793005ull + 1442695040888963407ull; return amp ? (int)((g_seed >> 33) % (2u * (unsigned)amp + 1)) - amp : 0; }
// `secs` mock seconds of render frames of `frame_us` (+- jitter); returns game time / wall time
static double run_model(game_t *g, uint64_t *t, double frame_us, int jitter, int mn, int mx, int allow, double secs, etr_vkn_tick_est *e) {
    const uint64_t t0 = *t; const double g0 = g->game_us;
    while (*t - t0 < (uint64_t)(secs * 1e6)) {
        *t += (uint64_t)(frame_us + jit(jitter));
        if (allow) g_adaptive(g, *t, mn, mx); else g_held(g, *t);
        if (e) etr_vkn_tick_est_step(e, g->S, (int64_t)g->carry, allow, 1, mn, mx);
    }
    return (g->game_us - g0) / (double)(*t - t0);
}

static void run_range(void) {
    int lo, hi, u;
    u = etr_vkn_tick_range(NULL, NULL, NULL, NULL, NULL, &lo, &hi); CHECK(!u && lo == 15 && hi == 60);
    u = etr_vkn_tick_range("0", NULL, NULL, NULL, NULL, &lo, &hi); CHECK(!u && lo == 15 && hi == 60);
    u = etr_vkn_tick_range("2", NULL, NULL, NULL, NULL, &lo, &hi); CHECK(!u && lo == 15 && hi == 60);
    u = etr_vkn_tick_range("0", NULL, NULL, "5", "500", &lo, &hi); CHECK(!u && lo == 10 && hi == 240);   // the old clamp, exactly
    u = etr_vkn_tick_range("0", NULL, NULL, "50", "40", &lo, &hi); CHECK(!u && lo == 50 && hi == 50);
    u = etr_vkn_tick_range("1", NULL, NULL, NULL, NULL, &lo, &hi); CHECK(u && lo == 15 && hi == ETR_VKN_TICK_MAXHZ_UNCAPPED);
    u = etr_vkn_tick_range("1", "0", NULL, NULL, NULL, &lo, &hi); CHECK(u && hi == 1000);
    u = etr_vkn_tick_range("1", "1", NULL, NULL, NULL, &lo, &hi); CHECK(!u && lo == 15 && hi == 60);    // paced: the old range
    u = etr_vkn_tick_range("1", NULL, "0", NULL, NULL, &lo, &hi); CHECK(!u && hi == 60);                // DM_VK_NATIVE_REALTIME=0
    u = etr_vkn_tick_range("1", NULL, NULL, NULL, "2000", &lo, &hi); CHECK(u && hi == 1000);
    u = etr_vkn_tick_range("1", NULL, NULL, "30", "90", &lo, &hi); CHECK(u && lo == 30 && hi == 90);
    printf("range: =0 15..60, =1 uncapped 15..%d, paced / REALTIME=0 15..60\n", ETR_VKN_TICK_MAXHZ_UNCAPPED);
}
static void run_speed(void) {
    static const double fps[] = {30, 40, 45, 60, 75, 90, 120, 144, 240};   // [fps-limit 3.12] + 40 / 45: the gear's limits (and 45's even fallback) keep real time
    for (unsigned i = 0; i < sizeof fps / sizeof *fps; i++) {
        game_t g = {0}; uint64_t t = 1000000;
        const double f = 1e6 / fps[i];
        run_model(&g, &t, f, 1, 15, 60, 1, 1.0, NULL);   // warm up on the old range, then the new one (a cvar change mid-run)
        const double sp = run_model(&g, &t, f, (int)(f * 0.08), 15, 1000, 1, 10.0, NULL);
        printf("speed MaxHz 1000 at %.0f fps: %.4fx\n", fps[i], sp);
        CHECK(sp > 0.995 && sp < 1.005);
    }
    game_t g = {0}; uint64_t t = 1000000;
    const double s75 = run_model(&g, &t, 1e6 / 75, 0, 15, 60, 1, 10.0, NULL), s120 = run_model(&g, &t, 1e6 / 120, 0, 15, 60, 1, 10.0, NULL);
    printf("speed MaxHz 60 (the old range) at 75 / 120 fps: %.2fx / %.2fx (fast28)\n", s75, s120);
    CHECK(s75 > 1.24 && s75 < 1.26 && s120 > 1.98 && s120 < 2.01);
    const double s12 = run_model(&g, &t, 1e6 / 12, 0, 15, 1000, 1, 10.0, NULL);   // below MinHz: slower than real time, as on the Switch
    CHECK(s12 > 0.79 && s12 < 0.81);
}
static void run_estimate(void) {
    static const double fps[] = {30, 75, 120, 240};
    for (unsigned i = 0; i < sizeof fps / sizeof *fps; i++) {
        game_t g = {0}; uint64_t t = 5000000; etr_vkn_tick_est e = {0};
        run_model(&g, &t, 1e6 / fps[i], 2, 15, 1000, 1, 0.2, &e);
        const double g0 = g.game_us, e0 = e.game_us;
        run_model(&g, &t, 1e6 / fps[i], (int)(1e6 / fps[i] * 0.1), 15, 1000, 1, 10.0, &e);
        const double r = (e.game_us - e0) / (g.game_us - g0);
        printf("estimate at %.0f fps: %.4f of the model's game time (adaptive %llu, held %llu)\n", fps[i], r, (unsigned long long)e.adaptive, (unsigned long long)e.held);
        CHECK(r > 0.995 && r < 1.005 && e.held == 0 && e.fixed == 0);
    }
    double fr = 0;   // the replay alone
    CHECK(etr_vkn_tick_replay(8333, 0, 15, 1000, &fr) == 121 && fr == 999960 / 121);
    // clamped up to 1/60: 16666 x 0.99996 = 16665 us -> ceil(60.006) = 61 (the game's own rounding; the carry brings the next one to 60)
    int h = etr_vkn_tick_replay(8333, 0, 15, 60, &fr); CHECK(h == 61 && fr == 999960 / 61);
    h = etr_vkn_tick_replay(8333, 16665 - 1000000 / 61, 15, 60, NULL); CHECK(h == 60);
    h = etr_vkn_tick_replay(200000, 0, 15, 1000, NULL); CHECK(h == 16);   // clamped down to 1/15: 66663 us -> ceil(15.0008)
}
static void run_held(void) {
    game_t g = {0}; uint64_t t = 1000000; etr_vkn_tick_est e = {0};
    run_model(&g, &t, 1e6 / 120, 0, 15, 1000, 1, 1.0, &e);   // gameplay at 120: the manager's hz 120
    CHECK(g.hz >= 120 && g.hz <= 121);
    const double a = run_model(&g, &t, 1e6 / 120, 0, 15, 1000, 0, 5.0, &e);   // a held stretch at the same rate: real time
    CHECK(a > 0.99 && a < 1.01);
    g.hz = 60; e.hz = 60;   // a stretch that began at 60 (a hitch): held 60 at 120 frames a second
    const double e0 = e.game_us, g0 = g.game_us; const uint64_t h0 = e.held;
    const double b = run_model(&g, &t, 1e6 / 120, 0, 15, 1000, 0, 5.0, &e);
    const double r = (e.game_us - e0) / (g.game_us - g0);
    printf("held: at its own rate %.3fx; held 60 at 120 fps %.3fx (estimate %.3f of it, %llu held frames)\n", a, b, r, (unsigned long long)(e.held - h0));
    CHECK(b > 1.98 && b < 2.01 && r > 0.99 && r < 1.01 && e.held - h0 >= 590);
    const double c = run_model(&g, &t, 1e6 / 30, 0, 15, 1000, 0, 5.0, NULL);   // held 60 at 30 frames a second: the residual catches up
    CHECK(c > 0.99 && c < 1.01);
}

// ---- the fake main image ----
enum { M_TICKOBJ = 0x71a1d08, M_S = 0x68d14a0, M_CARRY = 0x68d14a8, CV_FIXEDTIC = 0x6a12dd0, CV_ADAPTIVE = 0x6a12e48, CV_MINHZ = 0x6a12ec0,
       CV_MAXHZ = 0x6a12f38, CV_IMMEDIATE = 0x6a12fb0, CV_TIMESCALE = 0x6707b68, M_SIZE = 0x71a2000 };
static uint8_t *g_img; static uint64_t g_now;
static uint64_t m_now(void) { return g_now; }
static void put32(uint64_t off, uint32_t v) { memcpy(g_img + off, &v, 4); }
static void put64(uint64_t off, uint64_t v) { memcpy(g_img + off, &v, 8); }
static void cvar(uint64_t off, uint64_t block, int iv, float fv) { put64(off, (uint64_t)(uintptr_t)(g_img + block)); put32(block + 8, (uint32_t)iv); memcpy(g_img + block + 0xc, &fv, 4); }
static void image(int good) {
    g_img = mmap(NULL, M_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); CHECK(g_img != MAP_FAILED);
    static const struct { uint32_t off, word; } k[] = {{0xd3a540, 0xf94252a9}, {0xd3a544, 0xf90252a8}, {0xd3a560, 0x9ac80ac8}, {0xd3a57c, 0x529fac48},
                                                        {0xd3a580, 0x72a7efe8}, {0xd37b10, 0x3940c008}, {0xd37b14, 0x34001928}};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) put32(k[i].off, k[i].word);
    if (!good) put32(0xd3a560, 0xd503201f);
    cvar(CV_FIXEDTIC, 0x1000, 1, 0); cvar(CV_ADAPTIVE, 0x1020, 1, 0); cvar(CV_IMMEDIATE, 0x1040, 1, 0);
    cvar(CV_MINHZ, 0x1060, 15, 0); cvar(CV_MAXHZ, 0x1080, 1000, 0); cvar(CV_TIMESCALE, 0x10a0, 1, 1.0f);
    put64(M_TICKOBJ, (uint64_t)(uintptr_t)(g_img + 0x2000)); put32(0x2000, 30); g_img[0x2000 + 0x30] = 1;
}
static void run_census(void) {
    image(1);
    etr_vkn_tick_test_clock(m_now); g_now = 1000000;
    CHECK(etr_vkn_tick_install(g_img, M_SIZE) == 0);
    game_t g = {0}; uint64_t t = g_now;
    for (int i = 0; i < 1200; i++) {   // 10 mock seconds at 120 fps: the game writes its statics, our present reads them
        t += 8333 + (uint64_t)jit(400); g_adaptive(&g, t, 15, 1000);
        put64(M_S, g.S); put64(M_CARRY, g.carry); put32(0x2000, (uint32_t)g.hz); g_now = t;
        etr_vkn_tick_present();
    }
    etr_vkn_tick_census();
    t += 16700; g_adaptive(&g, t, 15, 1000); CHECK(g.hz == 60);   // a hitch frame (16.7 ms): the manager's hz drops to 60 ...
    put64(M_S, g.S); put64(M_CARRY, g.carry); g_now = t; etr_vkn_tick_present();
    g_img[0x2000 + 0x30] = 0;   // ... and a held stretch begins: 5 s at 120 fps with the manager held at 60
    for (int i = 0; i < 600; i++) { t += 8333; g_held(&g, t); g_now = t; etr_vkn_tick_present(); }
    etr_vkn_tick_census();
}
static void run_refused(void) {
    image(0);
    CHECK(etr_vkn_tick_install(g_img, M_SIZE) == -1);
    etr_vkn_tick_present(); etr_vkn_tick_census();   // nothing (off)
    CHECK(etr_vkn_tick_install(g_img, 0x1000) == -1);   // a too small image: refused
}

static int child(void (*fn)(void), char *buf, size_t n) {
    int p[2]; if (pipe(p)) return -1;
    fflush(stdout);
    const pid_t pid = fork();
    if (!pid) { dup2(p[1], 2); dup2(p[1], 1); close(p[0]); g_fails = 0; g_checks = 0; fn(); fprintf(stdout, "\nCHECKS %d\n", g_checks); fflush(stdout); fflush(stderr); _exit(g_fails); }
    close(p[1]); size_t got = 0; ssize_t k;
    while (got + 1 < n && (k = read(p[0], buf + got, n - 1 - got)) > 0) got += (size_t)k;
    buf[got] = 0; close(p[0]);
    int st = 0; waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 99;
}
static int run(void (*fn)(void), const char *name, char *buf, size_t n) {
    const int r = child(fn, buf, n);
    const char *c = strstr(buf, "\nCHECKS "); if (c) g_checks += atoi(c + 8);
    if (r || getenv("ETR_TEST_VERBOSE")) printf("---- %s exited %d; its log:\n%s\n----\n", name, r, buf);
    else { for (const char *l = buf; *l; ) { const char *e = strchr(l, '\n'); const size_t len = e ? (size_t)(e - l) : strlen(l);
               if (!strncmp(l, "range", 5) || !strncmp(l, "speed", 5) || !strncmp(l, "estimate", 8) || !strncmp(l, "held", 4) || strstr(l, "tick/10s")) printf("  %.*s\n", (int)len, l);
               l += len + (e ? 1 : 0); } }
    if (r) g_fails++;
    return r;
}
#define HAS(s) do { const int h_ = strstr(out, s) != NULL; CHECK(h_); if (!h_) printf("  missing: %s\n", s); } while (0)
#define HASNT(s) do { const int h_ = strstr(out, s) == NULL; CHECK(h_); if (!h_) printf("  unexpected: %s\n", s); } while (0)
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    static char out[1 << 18];
    run(run_range, "range", out, sizeof out);
    run(run_speed, "speed", out, sizeof out);
    run(run_estimate, "estimate", out, sizeof out);
    run(run_held, "held", out, sizeof out);
    run(run_census, "census", out, sizeof out);
    HAS("[vkn] tick: game speed by real time: com_adaptiveTickMinHz 15 / MaxHz 1000"); HAS("[vkn] tick/10s: presents 1200 (120.0 a second)");
    HAS("=> speed 1.00x"); HAS("MaxHz=1000"); HAS("held (allowHzChange 0) 600"); HAS("=> speed 2.00x"); HAS(RED "[vkn] tick/10s");
    run(run_refused, "refused", out, sizeof out);
    HAS("[vkn] tick: game speed"); HAS("the adaptive tick's code differs"); HASNT("tick/10s"); HASNT(RED);   // refused quietly (plain line)
    if (g_fails) { printf("etr_vkn_tick_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_tick_test: %d checks passed\n", g_checks);
    return 0;
}
