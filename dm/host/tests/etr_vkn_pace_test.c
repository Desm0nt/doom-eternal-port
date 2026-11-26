// [ETERNAL route B, pace 26.11] Host test of dm/host/hle_etr_vkn_pace.c (the window pacing of our own driver, DM_VK_NATIVE=1) on a mock
// clock: the "game" acquires a window texture, records for `work` ns of mock time, presents; the mock wait moves the clock to the slot.
//   rate60     period 16.67 ms (60 Hz), recording 1 / 5 / 12 ms a frame: ~60 presents a mock second whatever the recording speed
//   slow       recording 25 ms a frame (slower than the period): one present every 25 ms (40 a second), misses counted, no sleeps
//   eco30      period 33.3 ms (eco 30 fps): ~30 a second
//   blocks     the acquire returns no earlier than the texture's avail (its slot + one period), never later than needed
//   period     a period change (60 -> 30, the adaptive tier / eco) takes effect at the next present
//   default    [owner 26.11: no frame cap] DM_VK_NATIVE_PACE unset = 0 (uncapped): no sleeps, no period, no adaptive tier, the presenter's
//              period stays 0; statistics fed (the paced runs above set DM_VK_NATIVE_PACE=1)
//   unpaced    DM_VK_NATIVE_PACE=0: no sleeps, presents as fast as the recording (1 ms a frame: 1000 a second); statistics still fed
//   clamp      a slot further than DM_VK_NATIVE_PACE_MAX_MS ahead: the wait is clamped (red, counted)
//   feed       the statistics: the presenter's period (dm_present_period_set), dm_nvn_present_feed per present, the presented pair of the
//              present 8 back (display / CPU source), the profiler's GPU time once a completed frame
// Build + run: dm/host/tests/etr_vkn_test.sh (plain, ASan, TSan).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include "../hle_etr_vkn_pace.h"
#include "../../gfx/nvn/nvn_pace.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define MS 1000000ull

// ---- the mock clock ----
static uint64_t g_t = 1000 * MS, g_per = 16666667ull, g_ticks, g_maxwait;
static uint64_t m_now(void) { return g_t; }
static uint64_t m_wait(win_t *o, uint64_t at, uint64_t now) {
    (void)o; CHECK(now <= g_t);
    if (at <= g_t) return 0;
    const uint64_t w = at - g_t; g_t = at; if (w > g_maxwait) g_maxwait = w; return w;
}
static uint64_t m_period(const win_t *o, int tick) { (void)o; g_ticks += tick != 0; return g_per; }
static const etr_vkn_pace_ops k_ops = {m_now, m_wait, m_period};

// ---- the platform's statistics doors (strong here; weak in hle_etr_vkn_pace.c) ----
static double g_pp = -1; static uint64_t g_feeds, g_feed_have, g_feed_gpu, g_feed_slot, g_feed_period; static double g_feed_a, g_feed_b, g_feed_g;
void dm_present_period_set(double p) { g_pp = p; }
void dm_nvn_present_feed(uint64_t slot, uint64_t period, int have, double a_, double b_, double gpu_ms) {
    g_feeds++; g_feed_slot = slot; g_feed_period = period;
    if (have) { g_feed_have++; g_feed_a = a_; g_feed_b = b_; }
    if (gpu_ms >= 0) { g_feed_gpu++; g_feed_g = gpu_ms; }
}
static uint64_t g_pcount;   // the presenter's recorded presents
void dm_vk_presented_counts(uint64_t *count, uint64_t *disp) { *count = g_pcount; *disp = g_pcount / 2; }
int dm_vk_presented_pair(uint64_t n, double *a, double *b) { *a = n * 0.0166; *b = (n - 1) * 0.0166; return n % 2 ? 2 : 1; }
static uint64_t g_gpu_frames;
uint64_t vkn_mprof_gpu_last(double *ms) { *ms = 7.5; return g_gpu_frames; }

static win_t g_win;
static void reset(void) { memset(&g_win, 0, sizeof g_win); g_win.ntex = 3; g_win.interval = 1; }
// one frame of the game: acquire, record `work`, present; returns the slot
static uint64_t frame(uint64_t work) {
    const int idx = g_win.ntex ? g_win.next++ % g_win.ntex : 0;
    const uint64_t at = nvn_pace_avail(g_win.avail, idx);
    etr_vkn_pace_acquire(&g_win, idx);
    CHECK(g_t >= at);   // blocks until avail
    g_t += work;
    g_win.presents++;
    const uint64_t s = etr_vkn_pace_present(&g_win, idx);
    g_pcount++; g_gpu_frames++;
    etr_vkn_pace_feed(&g_win, s, 1);
    return s;
}
// presents in one mock second after a warm-up of `warm` frames
static unsigned rate(uint64_t work, unsigned warm) {
    for (unsigned i = 0; i < warm; i++) frame(work);
    const uint64_t t0 = g_t; unsigned n = 0;
    while (g_t - t0 < 1000 * MS) { frame(work); n++; }
    return n;
}
static void setup(const char *pace) {
    if (pace) setenv("DM_VK_NATIVE_PACE", pace, 1); else unsetenv("DM_VK_NATIVE_PACE");
    etr_vkn_pace_test_ops(&k_ops);
    CHECK(etr_vkn_pace_install() == 0);
    reset();
}

static void run_rate60(void) {
    setup("1");
    CHECK(etr_vkn_pace_level() == 1);
    const uint64_t works[3] = {1 * MS, 5 * MS, 12 * MS};
    for (int k = 0; k < 3; k++) {
        const unsigned n = rate(works[k], 10);
        printf("rate60 work %llu ms: %u presents a second\n", (unsigned long long)(works[k] / MS), n);
        CHECK(n >= 59 && n <= 61);
    }
    etr_vkn_pace_stats s; etr_vkn_pace_stats_get(&s);
    CHECK(s.sleeps > 0 && s.misses == 0 && s.clamps == 0 && s.period_ns == g_per);
    CHECK(g_maxwait <= 2 * g_per);   // a slot is at most one period ahead, avail one more
    CHECK(g_ticks == s.paced);       // the adaptive tier moved on once a present
    etr_vkn_pace_census();
}
static void run_slow(void) {
    setup("1");
    rate(25 * MS, 5);
    etr_vkn_pace_stats s0; etr_vkn_pace_stats_get(&s0);
    const unsigned n = rate(25 * MS, 0);
    etr_vkn_pace_stats s; etr_vkn_pace_stats_get(&s);
    printf("slow work 25 ms: %u presents a second, misses %llu, sleeps %llu\n", n, (unsigned long long)(s.misses - s0.misses), (unsigned long long)(s.sleeps - s0.sleeps));
    CHECK(n >= 39 && n <= 41);
    CHECK(s.misses - s0.misses >= 39 && s.sleeps == s0.sleeps);   // late every frame, never waits
}
static void run_eco30(void) {
    setup("1");
    g_per = 33333333ull;
    const unsigned n1 = rate(2 * MS, 10), n2 = rate(20 * MS, 5);
    printf("eco30: %u / %u presents a second (recording 2 / 20 ms)\n", n1, n2);
    CHECK(n1 >= 29 && n1 <= 31 && n2 >= 29 && n2 <= 31);
    CHECK(g_pp > 0.0333 && g_pp < 0.0334);
}
static void run_blocks(void) {
    setup("1");
    for (int i = 0; i < 6; i++) frame(1 * MS);
    // the texture of the next acquire was presented 3 frames ago: avail = its slot + one period, in the future at this speed
    const int idx = g_win.next % g_win.ntex; const uint64_t at = g_win.avail[idx];
    CHECK(at > g_t);
    const uint64_t t0 = g_t;
    frame(0);
    CHECK(t0 < at && g_t == at);   // (recording 0 ms: the clock stands where the acquire returned)
    // exactly until avail (the mock wait moves the clock there): the acquire returned at `at`, the present right after it
    CHECK(g_feed_slot >= at);
}
static void run_period(void) {
    setup("1");
    rate(2 * MS, 10);
    g_per = 33333333ull;   // eco on (dm_fps_setting) / the adaptive tier stepped down
    const unsigned n = rate(2 * MS, 3);
    printf("period 60 -> 30: %u presents a second after the change\n", n);
    CHECK(n >= 29 && n <= 31);
    g_per = 16666667ull;
    const unsigned m = rate(2 * MS, 3);
    CHECK(m >= 59 && m <= 61);
}
static void run_default(void) {
    setup(NULL);   // [owner 26.11] the default is uncapped
    CHECK(etr_vkn_pace_level() == 0);
    g_pp = -1; g_ticks = 0;
    const unsigned n = rate(13 * MS, 3), m = rate(40 * MS, 3);
    printf("default (uncapped) work 13 / 40 ms: %u / %u presents a second\n", n, m);
    CHECK(n >= 76 && n <= 78 && m == 25);   // as fast as the work: 1000 / 13 and 1000 / 40
    etr_vkn_pace_stats s; etr_vkn_pace_stats_get(&s);
    CHECK(s.sleeps == 0 && s.paced == 0 && s.misses == 0 && s.feeds == s.presents);
    CHECK(g_ticks == 0 && g_pp == -1 && g_feed_period == 0);   // no period asked (no adaptive tier), the presenter's period untouched
    etr_vkn_pace_census();
}
static void run_unpaced(void) {
    setup("0");
    CHECK(etr_vkn_pace_level() == 0);
    const unsigned n = rate(1 * MS, 3);
    printf("unpaced work 1 ms: %u presents a second\n", n);
    CHECK(n >= 999 && n <= 1001);
    etr_vkn_pace_stats s; etr_vkn_pace_stats_get(&s);
    CHECK(s.sleeps == 0 && s.paced == 0 && s.feeds == s.presents);   // statistics fed either way
    CHECK(g_feed_period == 0);
}
static void run_clamp(void) {
    setup("1");
    setenv("DM_VK_NATIVE_PACE_MAX_MS", "250", 1); etr_vkn_pace_install();
    frame(1 * MS);
    const int idx = g_win.next % g_win.ntex;
    g_win.avail[idx] = g_t + 5000 * MS;   // a clock jump
    const uint64_t t0 = g_t;
    etr_vkn_pace_acquire(&g_win, idx);
    CHECK(g_t - t0 == 250 * MS);
    etr_vkn_pace_stats s; etr_vkn_pace_stats_get(&s); CHECK(s.clamps == 1);
}
static void run_feed(void) {
    setup("1");
    for (int i = 0; i < 9; i++) frame(2 * MS);
    CHECK(g_feeds == 9 && g_feed_have == 0);   // the presenter has 9: the pair of the present 8 back needs 10
    frame(2 * MS);
    CHECK(g_feeds == 10 && g_feed_have == 1);
    CHECK(g_feed_a > 0.0331 && g_feed_a < 0.0333 && g_feed_b > 0.0165 && g_feed_b < 0.0167);   // presents 2 and 1 (n = 10 - 8)
    CHECK(g_feed_gpu == 10 && g_feed_g == 7.5);
    CHECK(g_pp > 0.01666 && g_pp < 0.01667 && g_feed_period == g_per);
    g_pcount++; etr_vkn_pace_feed(&g_win, 0, 1);   // no new completed GPU frame: no GPU time; the pair of present 3 (display)
    CHECK(g_feed_gpu == 10);
    etr_vkn_pace_stats s; etr_vkn_pace_stats_get(&s); CHECK(s.iv_disp + s.iv_cpu == 2);
    etr_vkn_pace_census();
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
               if (!strncmp(l, "rate60", 6) || !strncmp(l, "slow", 4) || !strncmp(l, "eco30", 5) || !strncmp(l, "period", 6) || !strncmp(l, "unpaced", 7) || !strncmp(l, "default", 7)) printf("  %.*s\n", (int)len, l);
               l += len + (e ? 1 : 0); } }
    if (r) g_fails++;
    return r;
}
#define HAS(s) do { const int h_ = strstr(out, s) != NULL; CHECK(h_); if (!h_) printf("  missing: %s\n", s); } while (0)
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    static char out[1 << 18];
    run(run_rate60, "rate60", out, sizeof out);
    HAS("[vkn] pace: DM_VK_NATIVE_PACE=1 (the Switch window"); HAS("the HLE's window pacer linked"); HAS("[vkn] pace/10s: presents ");
    HAS("period 16.67 ms (60.0 Hz)");
    run(run_slow, "slow", out, sizeof out);
    run(run_eco30, "eco30", out, sizeof out);
    run(run_blocks, "blocks", out, sizeof out);
    run(run_period, "period", out, sizeof out);
    run(run_default, "default", out, sizeof out); HAS("DM_VK_NATIVE_PACE=0 (uncapped (the default"); HAS("period 0.00 ms");
    run(run_unpaced, "unpaced", out, sizeof out); HAS("DM_VK_NATIVE_PACE=0 (uncapped");
    run(run_clamp, "clamp", out, sizeof out); HAS(RED "[vkn] pace: window texture");
    run(run_feed, "feed", out, sizeof out); HAS("presented intervals: display 1, CPU 1");
    if (g_fails) { printf("etr_vkn_pace_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_pace_test: %d checks passed\n", g_checks);
    return 0;
}
