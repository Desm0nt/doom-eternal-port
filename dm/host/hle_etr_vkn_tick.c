// [ETERNAL route B, owner 26.11: no frame cap, game speed by real time] The game's tick at DM_VK_NATIVE=1 (docs/NATIVE_PLAN_2026-11-25.md
// 2.1т «[решение автора 26.11: без лимита, скорость по реальному времени]»).
//
// Why the game ran fast unpaced (fast28: 75-120 presents a second, the lobby visibly sped up). The game's time is NOT a clock it reads: it
// counts game frames, and the frame loop decides how long a game frame is. main = update v983040 (work/exefs-update/main.raw):
//   frame loop 0xd376d4 (twin 0xd39b60): now_us = Sys_Microseconds (svc GetSystemTick -> guest_ns: real time, hle_os.c); residual
//     0x68d1478 += clamp(now - last, 0, 50 ms); frameUs = the game time manager's frame (vtable 0x65535a0 slot 0xe8: clock 0, +8 us).
//     com_fixedTic (1, the registered default) -> com_adaptiveTick && timescale == 1:
//       allowHzChange (tick object *(main+0x71a1d08) +0x30; set by a map spawn 0x1a52ca4 / 0x1a09544, re-decided at the end of every game
//       frame by 0x1a61210: 0 while a scripted / synced sequence asks for a constant hz) == 1 -> ImmediateMode -> 0xd3a4a4:
//         us = clamp(now - S, 1e6 / MaxHz, 1e6 / MinHz) * 0.99996 + carry (S = 0x68d14a0, carry 0x68d14a8); hz = ceil(1e6 / us);
//         SetGameHz(hz) (slot 0x98 = 0x1add2bc: every clock's frame = 999960 / hz us); carry = us - 1e6 / hz.
//         The residual is zeroed (0xd37b50): exactly ONE game frame of that length per render frame.
//       allowHzChange == 0 -> the tick object is reset to 30 Hz (0x2c1d658), the manager is not told (it holds its hz), the residual is
//         kept: game frames of the held length while the residual has them, at least one (do-while 0xd37b74..0xd37c50).
//   So in gameplay a render frame advances the game by its own real duration ONLY within [1/MaxHz, 1/MinHz]: Eternal registers 15 / 30
//   (the Switch: 30 fps, present interval 2), hle_args.c raised MaxHz to 60 for the old path's 60 Hz pacer. At 75-120 frames a second
//   (DM_VK_NATIVE=1 unpaced) every render frame still advanced 1/60 s: the game ran 1.25-2x fast. The GPU timestamps (package 2.6,
//   NVN ticks = ns x 384/625 as the old path) feed only the renderer's dynamic resolution, not the game's time.
// The fix is the engine's own: the PC build of the same engine registers MaxHz 1000 / MinHz 30 (docs/native/ETR-PC-FRAME.md). At
// DM_VK_NATIVE=1 uncapped (DM_VK_NATIVE_PACE=0, the default) hle_args.c passes com_adaptiveTickMaxHz 1000 (etr_vkn_tick_range): one game
// frame per render frame, as long as the render frame took, at any frame rate from 15 to 1000. DM_VK_NATIVE_REALTIME=0 keeps 60.
// What still follows the frame rate: a held stretch (allowHzChange 0) runs frames of the held hz (the hz of the last adaptive frame before
// it): real time while the frame rate stays near it, faster when the frames get shorter (DOOM 2016 HLE-39 capped the presents at the held
// hz there; the owner's rule now: no cap - the census shows how often and how fast, see etr_vkn_tick_census).
// The census ("[vkn] tick/10s", DM_VK_NATIVE=1; DM_VK_NATIVE_TICKLOG=0 silences it): presents, adaptive game frames, held frames, the
// game's cvars and tick object as it sees them, and the game time advanced per wall time (speed 1.00 = real time) estimated from the
// adaptive tick's own statics (etr_vkn_tick_est_step). It reads main's data only (no write, no hook); a build whose code differs is refused
// (a plain line: the command-line range still applies).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "hle_etr_vkn_tick.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"

// ---- the range (hle_args.c) ----
int etr_vkn_tick_range(const char *env_native, const char *env_pace, const char *env_rt, const char *env_min, const char *env_max, int *lo, int *hi) {
    const int native = env_native && !strcmp(env_native, "1");
    const int paced = env_pace && !strcmp(env_pace, "1");   // DM_VK_NATIVE_PACE: default 0 (uncapped), hle_etr_vkn_pace.c
    const int rt = !(env_rt && !strcmp(env_rt, "0"));
    const int unc = native && !paced && rt;
    const int top = unc ? ETR_VKN_TICK_MAXHZ_UNCAPPED : 240;
    int l = env_min && *env_min ? atoi(env_min) : 15, h = env_max && *env_max ? atoi(env_max) : unc ? ETR_VKN_TICK_MAXHZ_UNCAPPED : 60;
    if (l < 10) l = 10;
    if (h > top) h = top;
    if (h < l) h = l;
    *lo = l; *hi = h;
    return unc;
}

// ---- the estimate ----
int etr_vkn_tick_replay(uint64_t d_us, int64_t carry_us, int min_hz, int max_hz, double *frame_us) {
    const uint64_t lo = max_hz > 0 ? 1000000u / (unsigned)max_hz : 0, hi = min_hz > 0 ? 1000000u / (unsigned)min_hz : d_us;
    uint64_t c = d_us < lo ? lo : d_us;   // the game: csel against 1e6/MaxHz, then 1e6/MinHz (0xd3a560..0xd3a574)
    if (c > hi) c = hi;
    const float us = (float)c * 0.99996f + (float)(uint64_t)carry_us;   // fmul by 0x3f7ffd62, + ucvtf carry
    const uint64_t u = (uint64_t)us;                                     // fcvtzu
    const int hz = u ? (int)ceilf(1000000.0f / (float)u) : max_hz > 0 ? max_hz : 30;   // frintp
    if (frame_us) *frame_us = hz > 0 ? (double)(999960 / hz) : 0.0;
    return hz;
}
void etr_vkn_tick_est_step(etr_vkn_tick_est *e, uint64_t s_us, int64_t carry_us, int allow, int adaptive, int min_hz, int max_hz) {
    e->presents++;
    if (s_us && s_us != e->prev_s) {   // the adaptive tick ran (once per adaptive game frame) since the last present
        if (e->prev_s && s_us > e->prev_s) {
            double f = 0; e->hz = etr_vkn_tick_replay(s_us - e->prev_s, e->prev_carry, min_hz, max_hz, &f);
            e->game_us += f; e->adaptive++;
        }
        e->prev_s = s_us; e->prev_carry = carry_us;
        return;
    }
    e->prev_carry = carry_us;
    if (!adaptive) { e->game_us += 999960.0 / 30; e->fixed++; return; }   // the fixed 30 Hz tick (0xd37d1c / 0xd37e04)
    // no adaptive call: a held frame (allowHzChange 0: at least one game frame of the held hz), or the call is still to come (counted then)
    if (!allow) { e->game_us += e->hz > 0 ? (double)(999960 / e->hz) : 999960.0 / 30; e->held++; }
}

// ---- the census ----
// main's data (update v983040): the tick object pointer, the adaptive tick's statics, the cvars (object: +0 pointer to its value block,
// int at +8, float at +0xc; how the frame loop reads them)
enum { M_TICKOBJ = 0x71a1d08, M_S = 0x68d14a0, M_CARRY = 0x68d14a8, CV_FIXEDTIC = 0x6a12dd0, CV_ADAPTIVE = 0x6a12e48, CV_MINHZ = 0x6a12ec0,
       CV_MAXHZ = 0x6a12f38, CV_IMMEDIATE = 0x6a12fb0, CV_TIMESCALE = 0x6707b68, M_END = 0x71a1d10 };
static const struct { uint32_t off, word; } k_code[] = {   // 0xd3a4a4 (the adaptive tick) and 0xd37b10 (the allowHzChange test)
    {0xd3a540, 0xf94252a9}, {0xd3a544, 0xf90252a8}, {0xd3a560, 0x9ac80ac8}, {0xd3a57c, 0x529fac48}, {0xd3a580, 0x72a7efe8},
    {0xd37b10, 0x3940c008}, {0xd37b14, 0x34001928}};
extern int dm_guest_heap_readable(uint64_t a, size_t n) __attribute__((weak));
static const uint8_t *g_mb; static uint64_t g_msz;
static int g_on, g_log = 1;
static etr_vkn_tick_est g_est;   // the presenting thread only
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;   // g_est against the census thread
static uint64_t g_census_t;
static int g_allow_last = -1, g_hz_tick = -1, g_cv[6]; static float g_ts = -1.f;

static uint64_t (*g_test_now)(void);   // host tests: a mock wall clock (us)
void etr_vkn_tick_test_clock(uint64_t (*now_us)(void)) { g_test_now = now_us; }
static uint64_t mono_us(void) { if (g_test_now) return g_test_now(); struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000u; }
static int readable(uint64_t a, size_t n) {
    if (!a || (a & 3)) return 0;
    if (a >= (uint64_t)(uintptr_t)g_mb && a + n <= (uint64_t)(uintptr_t)g_mb + g_msz) return 1;
    return dm_guest_heap_readable && dm_guest_heap_readable(a, n);
}
static uint64_t rd64(uint64_t off) { return __atomic_load_n((const uint64_t *)(g_mb + off), __ATOMIC_RELAXED); }
static int cv_i(uint64_t off) { const uint64_t p = rd64(off); return readable(p + 8, 4) ? __atomic_load_n((const int32_t *)(uintptr_t)(p + 8), __ATOMIC_RELAXED) : -999; }
static float cv_f(uint64_t off) { const uint64_t p = rd64(off); if (!readable(p + 0xc, 4)) return -1.f; float f; memcpy(&f, (const void *)(uintptr_t)(p + 0xc), 4); return f; }

int etr_vkn_tick_install(const void *main_base, uint64_t main_size) {
    const char *e = getenv("DM_VK_NATIVE_TICKLOG"); g_log = !(e && !strcmp(e, "0"));
    g_mb = (const uint8_t *)main_base; g_msz = main_size;
    const char *why = NULL;
    if (!g_mb || g_msz < M_END) why = "the main image is too small";
    for (unsigned i = 0; !why && i < sizeof k_code / sizeof *k_code; i++) { uint32_t w; memcpy(&w, g_mb + k_code[i].off, 4); if (w != k_code[i].word) why = "the adaptive tick's code differs (another build; host tests: a fake main)"; }
    const char *rt = getenv("DM_VK_NATIVE_REALTIME"), *pc = getenv("DM_VK_NATIVE_PACE");
    int lo, hi; const int unc = etr_vkn_tick_range("1", pc, rt, getenv("DM_ETERNAL_TICK_MIN"), getenv("DM_ETERNAL_TICK_MAX"), &lo, &hi);
    const char *adt = getenv("DM_ETERNAL_ADAPTIVE_TICK");
    const char *mode = adt && *adt == '0' ? "none: DM_ETERNAL_ADAPTIVE_TICK=0 keeps the game's 15 / 30"
                     : unc ? "DM_VK_NATIVE=1 uncapped: one game frame per render frame, as long as it took, 15..1000 Hz (the PC values)"
                           : "DM_VK_NATIVE_PACE=1 or DM_VK_NATIVE_REALTIME=0: the old 60";
    LOG("[vkn] tick: game speed by real time: com_adaptiveTickMinHz %d / MaxHz %d on the command line (%s); census %s%s", lo, hi, mode,
        !g_log ? "off (DM_VK_NATIVE_TICKLOG=0)" : why ? "off: " : "\"[vkn] tick/10s\" (the game's adaptive tick statics, read only)", why && g_log ? why : "");
    if (why) { g_mb = NULL; return -1; }
    g_on = g_log; g_census_t = mono_us();
    pthread_mutex_lock(&g_mu); memset(&g_est, 0, sizeof g_est); pthread_mutex_unlock(&g_mu);
    return 0;
}

// [fps1s 27.11] DM_VK_NATIVE_FPS1S=1: one line a second "[vkn] fps/1s" (frames, avg / worst / 1 %-low frame from the present intervals) so a
// replay run can split the route in motion from the stand and see the dips, not only 10 s means. Off by default (a diagnostic report).
static int g_fps1s = -1; static uint64_t g_f_last, g_f_win; static uint32_t g_f_iv[2048], g_f_n;
static int f_cmp(const void *a, const void *b) { const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? 1 : x > y ? -1 : 0; }
static void fps1s_step(void) {
    if (g_fps1s < 0) { const char *e = getenv("DM_VK_NATIVE_FPS1S"); g_fps1s = e && atoi(e) > 0; }
    if (!g_fps1s) return;
    const uint64_t t = mono_us();
    if (g_f_last && g_f_n < 2048) g_f_iv[g_f_n++] = (uint32_t)(t - g_f_last);
    g_f_last = t; if (!g_f_win) g_f_win = t;
    if (t - g_f_win < 1000000 || !g_f_n) return;
    uint64_t sum = 0; for (uint32_t i = 0; i < g_f_n; i++) sum += g_f_iv[i];
    qsort(g_f_iv, g_f_n, sizeof g_f_iv[0], f_cmp);
    const uint32_t k = g_f_n / 100;   // the 1 % slowest frames: their mean = the "1 % low"
    uint64_t ls = 0; for (uint32_t i = 0; i <= k && i < g_f_n; i++) ls += g_f_iv[i];
    const double low = (double)ls / (double)(k + 1);
    LOG("[vkn] fps/1s: %u frames in %.0f ms: avg %.1f ms (%.1f fps), worst %.1f ms (%.1f fps), 1%% low %.1f ms (%.1f fps), mono %.3f", g_f_n, (t - g_f_win) / 1000.0,
        sum / 1000.0 / g_f_n, g_f_n * 1e6 / (double)sum, g_f_iv[0] / 1000.0, 1e6 / g_f_iv[0], low / 1000.0, 1e6 / low, t / 1e6);
    g_f_n = 0; g_f_win = t;
}

void etr_vkn_tick_present(void) {
    if (!g_on) return;
    fps1s_step();
    const uint64_t tp = rd64(M_TICKOBJ);
    const int allow = readable(tp + 0x30, 1) ? __atomic_load_n((const uint8_t *)(uintptr_t)(tp + 0x30), __ATOMIC_RELAXED) : 1;
    const int hzt = readable(tp, 4) ? __atomic_load_n((const int32_t *)(uintptr_t)tp, __ATOMIC_RELAXED) : -1;
    const int fx = cv_i(CV_FIXEDTIC), ad = cv_i(CV_ADAPTIVE), im = cv_i(CV_IMMEDIATE), mn = cv_i(CV_MINHZ), mx = cv_i(CV_MAXHZ);
    const float ts = cv_f(CV_TIMESCALE);
    const int adaptive = fx > 0 && ad > 0 && im > 0 && ts == 1.f;
    pthread_mutex_lock(&g_mu);
    etr_vkn_tick_est_step(&g_est, rd64(M_S), (int64_t)rd64(M_CARRY), allow, adaptive, mn > 0 ? mn : 15, mx > 0 ? mx : 30);
    g_allow_last = allow; g_hz_tick = hzt; g_cv[0] = fx; g_cv[1] = ad; g_cv[2] = im; g_cv[3] = mn; g_cv[4] = mx; g_ts = ts;
    pthread_mutex_unlock(&g_mu);
}

// [Р1 2.12] the hang watch (hle_hangwatch.c): presents and game frames (adaptive + held + fixed) counted so far; 0 = the census is off
int etr_vkn_tick_counts(uint64_t *presents, uint64_t *game_frames) {
    if (!g_on) { *presents = *game_frames = 0; return 0; }
    pthread_mutex_lock(&g_mu);
    *presents = g_est.presents; *game_frames = g_est.adaptive + g_est.held + g_est.fixed;
    pthread_mutex_unlock(&g_mu);
    return 1;
}

void etr_vkn_tick_census(void) {
    if (!g_on) return;
    static etr_vkn_tick_est p;
    pthread_mutex_lock(&g_mu);
    const etr_vkn_tick_est s = g_est; const int allow = g_allow_last, hzt = g_hz_tick, fx = g_cv[0], ad = g_cv[1], im = g_cv[2], mn = g_cv[3], mx = g_cv[4]; const float ts = g_ts;
    pthread_mutex_unlock(&g_mu);
    const uint64_t t = mono_us(), wall = t > g_census_t ? t - g_census_t : 0;
    g_census_t = t;
    const uint64_t n = s.presents - p.presents;
    if (!n) { p = s; return; }
    const double game = s.game_us - p.game_us, speed = wall ? game / (double)wall : 0.0;
    const int off = n >= 30 && (speed < 0.9 || speed > 1.1);
    LOG("%s[vkn] tick/10s: presents %llu (%.1f a second); game frames: adaptive %llu (hz %d), held (allowHzChange 0) %llu, fixed 30 Hz %llu; "
        "game time ~%.0f ms in %.0f ms => speed %.2fx; cvars com_fixedTic=%d com_adaptiveTick=%d ImmediateMode=%d MinHz=%d MaxHz=%d timescale=%.2f; "
        "tick object hz %d allowHzChange %d", off ? RED : "", (unsigned long long)n, wall ? n * 1e6 / (double)wall : 0.0,
        (unsigned long long)(s.adaptive - p.adaptive), s.hz, (unsigned long long)(s.held - p.held), (unsigned long long)(s.fixed - p.fixed),
        game / 1000.0, wall / 1000.0, speed, fx, ad, im, mn, mx, ts, hzt, allow);
    p = s;
}
#endif
