// [ETERNAL route B, pace 26.11] Frame pacing of our own driver, DM_VK_NATIVE=1 (docs/NATIVE_PLAN_2026-11-25.md 2.1 «[темп 26.11]»).
//
// Why: package 2.1 answers nvnWindowAcquireTexture / nvnQueuePresentTexture itself (hle_etr_vkn_frame.c n_acquire / n_present ->
// vkn_mtf_present -> the presenter, android/vulkan_present.cpp), so the HLE's window (hle_nvn.c) never ran: no pacer, the acquire never
// blocked, and the engine (built for the Switch's vsync) ran its frames at whatever the swapchain allowed (fast28 lobby: 75-120 presents a
// second on the 120 Hz Mi 14 Ultra): logic and animations sped up. The HLE's present also fed the on-screen counter (fstat_present ->
// dm_frame_stats -> jni nativeFrameStats), perf.txt (dm_perf_present -> also dm_3d_scale_feed) and the presenter's period
// (dm_present_period: DM_FRAME_PACING's desired display times, the ADPF target): at =1 the counter stayed empty, the period 0.
//
// What (the HLE's code, not a copy of it):
//   acquire   the texture may be acquired again at avail[idx] = its display slot + one period; the acquiring thread waits for it in
//             dm_nvn_pace_acquire (hle_nvn.c: the block that was inside the HLE's nvnWindowAcquireTexture, moved out unchanged: sleep,
//             no spin; the time-constraint declaration; DM_DETCLOCK: the guest clock, no sleep for the slot, DM_DETCLOCK_PACE steps).
//             Nothing is locked while it waits: the END_FRAME gate (vkn_mtf_gate), the event signal (vkn_mtf_poke on the job's thread)
//             and the waits of other threads go on; the wait is bounded by the slot (at most two periods ahead, clamped at
//             DM_VK_NATIVE_PACE_MAX_MS against a clock / period jump, counted, red).
//   present   before our present: the period (dm_nvn_pace_period: DM_PRESENT_HZ / the screen's tier / DM_PRESENT_INTERVAL / the game's
//             nvnWindowSetPresentInterval / eco 30 fps (dm_fps_setting) / the adaptive tier DM_PACE_ADAPT, moved on once a present), the
//             slot and avail[idx] (nvn_pace_present, gfx/nvn/nvn_pace.h, the HLE's arithmetic), the presenter's period
//             (dm_present_period_set, gfx/vulkan/nvn_vk.c). After it: dm_nvn_present_feed (hle_nvn.c: fstat_present, @display_ms, the
//             presented interval of the present 8 back -> g_pres_iv, DM_NVN_UB, dm_perf_present) with the presented times of our presents
//             (dm_vk_presented_pair, vulkan_present.cpp: the display's actualPresentTime from VK_GOOGLE_display_timing when DM_FRAME_PACING=1
//             has it for both, else the CPU time at vkQueuePresentKHR's return) and the GPU time of the newest completed frame
//             (vkn_mprof_gpu_last: the overlay's GPU column).
// Switches (read once at install):
//   DM_VK_NATIVE_PACE         0 (default since the owner's decision 26.11: no frame cap, the game's speed by real time, hle_etr_vkn_tick.c):
//                             uncapped - no acquire sleep, no period, no adaptive tier (dm_nvn_pace_period is never called); the on-screen
//                             counter, perf.txt and dm_perf_present still get the presented intervals of our real presents.
//                             1 = paced as the HLE (an experiment: the Switch window, 60 / the adaptive tier)
//   DM_VK_NATIVE_PACE_MAX_MS  250: the longest acquire wait (a slot further ahead is a jump of the clock or the period: clamped, red)
// Census (10 s, "[vkn] pace/10s"): presents (a second), paced sleeps (count, ms), the period, misses (presents later than their slot;
// resyncs = a period or more late: the cadence restarts), clamps, the source of the presented intervals, the presenter's late count.
//
// [fps-limit 3.12] The gear's frame rate limit at DM_VK_NATIVE_PACE=0 (owner 3.12: «no limit / 30 / 45 / 60 / 90»; the default stays no
// limit, the owner's decision 26.11). docs/NATIVE_ROADMAP_2026-11-27.md Р24, KB SYNC-21.
//   the value   DM_PRESENT_MAX_HZ at install (frontend-common GearPages.fpsLimit sets it from the pref "fps_limit"; 0 / unset = none),
//               live from the gear: PaceVote.setCap -> perf_android.c JNI -> nvn_present_cap_set below (the next acquire / present).
//   the rate    nvn_pace_limit_hz (gfx/nvn/nvn_pace.h): a whole fraction of the screen's refresh within 2 % of the limit (30 / 60 on
//               120 Hz, 45 / 90 on the 90 Hz mode the window asks for), else the largest whole fraction below it (45 -> 40 while the panel is
//               still at 120) only at DM_PRESENT_UNEVEN=0; default (3.12 s72) the limit itself. The refresh: the presenter's (VK_GOOGLE_display_timing, the panel's own
//               vsync period) when it agrees with the window's display within 1 %, else the window's display (a mode switch just happened).
//   the wait    the window's slots of the Switch semantics above (nvn_pace_present: a texture is acquired again at its slot + one period),
//               but on our own clock (CLOCK_MONOTONIC) and our own sleep (clock_nanosleep to the absolute time): no HLE window, no adaptive
//               tier, no time-constraint declaration. A frame slower than the limit never waits (late: the cadence keeps or restarts).
//               Every change of the limit restarts the slots (no wait left over from the old period).
//   the screen  DM_VK_NATIVE_LIMIT_TIMING=1 (default): while the limit holds the frames (at most 4 of the last 16 presents missed their
//               slot), the presenter gets the period (dm_present_period_set) and gives every present a desired display time on the vsync
//               grid (android/vulkan_present.cpp namespace pace, VK_GOOGLE_display_timing; enabled at device creation when DM_FRAME_PACING
//               is unset), so a frame whose GPU work ends a little early or late is still shown on its own vsync (no 1-vsync jitter at 120 Hz).
//               While the game is slower than the limit: period 0, the presents go out as at no limit. =0: no desired times (the wait alone).
//   the game    its speed is untouched: the tick range stays the uncapped one (hle_etr_vkn_tick.c: MaxHz 1000, one game frame lasts as long as
//               its render frame), so at 30 the game does not slow down (tick test "speed" 30 / 40 / 45 / 60 / 90: 1.00x).
//   the counter the presented intervals of our presents (as at no limit): the real rate.
//   the display hle_nvn.c dm_pace_cap_hz = the limit (ADPF target = its period; the vote: 30 -> 60 Hz mode by the pace-vote rule, 45 / 90 ->
//               90 Hz, nvn_pace_limit_vote_hz in perf_android.c), PaceVote.java asks the window for that mode.
//   DM_VK_NATIVE_PACE=1 (the HLE window experiment) ignores the limit (its own period).
// Census: "limit L Hz -> R Hz (screen S Hz, held H of 16, timed T)" in the 10 s line while a limit is set.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../gfx/nvn/nvn_pace.h"
#include "hle_etr_vkn_pace.h"
#include "hle_etr_vkn_nvnd.h"   // [7.3 3.12] ETR_NU: the census of route B's calls into the HLE NVN code

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
// hle_nvn.c (the HLE's window), gfx/vulkan/nvn_vk.c, android/vulkan_present.cpp, gfx/vkn/vkn_mprof.c; weak: host tests link none of them
extern uint64_t dm_nvn_pace_now(void) __attribute__((weak));
extern uint64_t dm_nvn_pace_acquire(NVNwindow *w, uint64_t at, uint64_t now) __attribute__((weak));
extern uint64_t dm_nvn_pace_period(const NVNwindow *w, int tick) __attribute__((weak));
extern void dm_nvn_present_feed(uint64_t slot, uint64_t period, int have, double a_, double b_, double gpu_ms) __attribute__((weak));
extern void dm_present_period_set(double period) __attribute__((weak));
extern int dm_vk_presented_pair(uint64_t n, double *a, double *b) __attribute__((weak));
extern void dm_vk_presented_counts(uint64_t *count, uint64_t *disp) __attribute__((weak));
extern uint64_t dm_present_late_count(void) __attribute__((weak));
extern uint64_t vkn_mprof_gpu_last(double *ms) __attribute__((weak));
// [fps 29.11] the counter's CPU column: the frame's CPU time (hle_etr_vkn_frame.c) into the 0.5 s window (hle_nvn.c); weak: host tests
extern uint64_t etr_vkn_frame_cpu_last(double *ms) __attribute__((weak));
extern void dm_frame_cpu_feed(double ms, int kind) __attribute__((weak));
// [fps-limit 3.12] the screen's refresh: the window's display (android/front_android.c via gfx/vulkan/nvn_vk.c; follows onDisplayChanged)
// and the presenter's own (vulkan_present.cpp: VK_GOOGLE_display_timing's refresh duration, ns; 0 = not known)
extern double mtl_display_refresh(void) __attribute__((weak));
extern uint64_t dm_present_refresh_ns(void) __attribute__((weak));

static int g_level = 0, g_inst, g_have;   // [owner 26.11] default 0: uncapped
static uint64_t g_max_ns = 250000000ull;
static etr_vkn_pace_ops g_test;   // host tests
static _Atomic uint64_t c_acq, c_sleeps, c_sleep_ns, c_clamps, c_pres, c_paced, c_miss, c_resync, c_feeds, c_iv_disp, c_iv_cpu, c_iv_none, c_gpu, g_period;
static uint64_t g_census_t;   // the last census (monotonic ns)
static uint64_t g_gpu_n;   // the profiler's completed frames already fed (the presenting thread)
static uint64_t g_cpu_n;   // [fps 29.11] the same for the frame's CPU time
// [fps-limit 3.12] the limit (Hz, 0 = none) and its generation (every change), written by install / nvn_present_cap_set (any thread);
// the rest belongs to the presenting thread (n_acquire / n_present run on the game's render thread)
static _Atomic int g_lim, g_lim_live;
static _Atomic unsigned g_lim_gen;
static int g_uneven, g_ltiming = 1;
static unsigned g_lim_seen;           // the generation the window's slots were made for
static uint32_t g_lhist;              // the last presents under the limit: bit = missed its slot
static int g_lwas;                    // the presenter has a period from us (to clear it once)
static _Atomic uint64_t c_lpres, c_ltimed, c_lchg, g_lhz_milli, g_lscr_milli;
static _Atomic int g_lheld;           // of the last 16 presents, how many made their slot
// [fps-limit 3.12] the run's evenness number: the presented intervals fed in this 10 s window (the pair 8 back; display times when the present
// had a desired time, else the CPU time of vkQueuePresentKHR's return): count, sum / sum of squares (us), the longest, on the period (+-1 ms)
static _Atomic uint64_t c_iv_n, c_iv_sum, c_iv_sq, c_iv_max, c_iv_on, c_iv_dn;

static uint64_t r_now(void) { return g_test.now ? g_test.now() : dm_nvn_pace_now ? (ETR_NU_E(ETR_NU_PACE_NOW), dm_nvn_pace_now()) : 0; }
static uint64_t r_wait(win_t *o, uint64_t at, uint64_t now) { return g_test.wait ? g_test.wait(o, at, now) : dm_nvn_pace_acquire ? (ETR_NU_E(ETR_NU_PACE_WAIT), dm_nvn_pace_acquire((NVNwindow *)o, at, now)) : 0; }
static uint64_t r_period(const win_t *o, int tick) { return g_test.period ? g_test.period(o, tick) : dm_nvn_pace_period ? (ETR_NU_E(ETR_NU_PACE_PERIOD), dm_nvn_pace_period((const NVNwindow *)o, tick)) : 0; }
static int have_ops(void) { return (g_test.now && g_test.wait && g_test.period) || (dm_nvn_pace_now && dm_nvn_pace_acquire && dm_nvn_pace_period); }

void etr_vkn_pace_test_ops(const etr_vkn_pace_ops *ops) { if (ops) g_test = *ops; else memset(&g_test, 0, sizeof g_test); g_have = have_ops(); }
int etr_vkn_pace_level(void) { return g_level; }

static uint64_t mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? atoi(e) : d; }

// ---- [fps-limit 3.12] ----
static int lim_parse(const char *e) {   // DM_PRESENT_MAX_HZ: 0 / unset = none; 1..9 are not a limit (a typo), above 1000 neither
    if (!e) return 0;
    while (*e == ' ' || *e == '\t') e++;
    const int v = atoi(e);
    return v >= 10 && v <= 1000 ? v : 0;
}
static uint64_t l_now(void) { return g_test.now ? g_test.now() : mono_ns(); }
static uint64_t l_wait(win_t *o, uint64_t at, uint64_t now) {   // sleep until `at` (CLOCK_MONOTONIC, absolute); returns the ns asked for
    if (g_test.wait) return g_test.wait(o, at, now);
    if (at <= now) return 0;
    struct timespec ts = {(time_t)(at / 1000000000ull), (long)(at % 1000000000ull)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
    return at - now;
}
static double l_screen_hz(void) {
    if (g_test.screen_hz) return g_test.screen_hz();
    const double d = mtl_display_refresh ? mtl_display_refresh() : 0;
    const uint64_t r = dm_present_refresh_ns ? dm_present_refresh_ns() : 0;
    const double p = r > 1000000ull && r < 100000000ull ? 1e9 / (double)r : 0;
    if (p > 0 && (d <= 0 || (p > d * 0.99 && p < d * 1.01))) return p;   // the panel's own vsync period (a mode switch: the display's first)
    return d > 0 ? d : p;
}
// The window's slots made for another limit (or another period scheme) start again: no wait left over, the cadence restarts at the next present
static void lim_sync(win_t *o) {
    const unsigned gen = atomic_load_explicit(&g_lim_gen, memory_order_acquire);
    if (gen == g_lim_seen) return;
    g_lim_seen = gen; o->pace = 0; memset(o->avail, 0, sizeof o->avail); g_lhist = 0;
}
int etr_vkn_pace_limit_hz(void) { return g_inst && !g_level ? atomic_load_explicit(&g_lim, RLX) : 0; }
// the live gear limit (PaceVote.setCap -> perf_android.c JNI; weak there): any thread, takes effect at the next acquire / present
void nvn_present_cap_set(int hz) {
    const int v = hz >= 10 && hz <= 1000 ? hz : 0, was = atomic_exchange(&g_lim, v);
    atomic_store(&g_lim_live, 1);
    if (v == was) return;
    atomic_fetch_add_explicit(&g_lim_gen, 1, memory_order_release); atomic_fetch_add_explicit(&c_lchg, 1, RLX);
    LOG("[vkn] pace: frame rate limit %d -> %d Hz from the gear (live%s)", was, v,
        !g_inst ? "; route B not installed yet: kept for it" : g_level ? "; DM_VK_NATIVE_PACE=1 paces as the HLE window: ignored" : "");
}

int etr_vkn_pace_install(void) {
    const char *e = getenv("DM_VK_NATIVE_PACE");
    g_level = !e || !*e ? 0 : !strcmp(e, "0") ? 0 : !strcmp(e, "1") ? 1 : -1;   // [owner 26.11: no frame cap] default 0
    if (g_level < 0) { LOG(RED "[vkn] DM_VK_NATIVE_PACE=%s: not 0 / 1, using 0", e); g_level = 0; }
    const int mx = env_int("DM_VK_NATIVE_PACE_MAX_MS", 250); g_max_ns = (uint64_t)(mx > 0 ? mx : 250) * 1000000ull;
    g_have = have_ops(); g_inst = 1; g_census_t = mono_ns();
    LOG("[vkn] pace: DM_VK_NATIVE_PACE=%d (%s), DM_VK_NATIVE_PACE_MAX_MS=%llu; the HLE's window pacer %s; presented times %s; GPU column %s", g_level,
        g_level ? "the Switch window: a present gets its display slot, its texture is acquired again at slot + one period (the acquire sleeps)"
                : "uncapped (the default, owner 26.11): frames as fast as the work and the swapchain allow; no acquire sleep, no adaptive tier; the game's time follows real time by its adaptive tick (hle_etr_vkn_tick.c)",
        (unsigned long long)(g_max_ns / 1000000ull), g_have ? "linked (hle_nvn.c: period, adaptive tier, eco 30, detclock)" : "not linked: unpaced",
        dm_vk_presented_pair ? "from the presenter (display timing when DM_FRAME_PACING=1, else vkQueuePresentKHR's return)" : "none",
        vkn_mprof_gpu_last ? "the profiler's completed frames" : "none");
    // [fps-limit 3.12] the gear's limit at the start (a live value that came first wins: the gear was saved after the start)
    { const char *ue = getenv("DM_PRESENT_UNEVEN"), *te = getenv("DM_VK_NATIVE_LIMIT_TIMING"), *le = getenv("DM_PRESENT_MAX_HZ");
      // [3.12 s72] default 1 (owner 3.12: «45 must show 45 even on 60 Hz»): HyperOS kept the panel at 120 under the 90 Hz request (F45t: 40.0);
      // the limit itself on any screen (45: 3-3-2 refreshes on 120 Hz, 2-1-1 on 60 Hz, mean 22.2 ms); =0: the old even fallback (45 -> 40)
      g_uneven = !(ue && *ue == '0'); g_ltiming = !(te && *te == '0');
      if (!atomic_load(&g_lim_live)) { const int v = lim_parse(le), was = atomic_exchange(&g_lim, v); if (v != was) atomic_fetch_add_explicit(&g_lim_gen, 1, memory_order_release); }
      const int lim = atomic_load(&g_lim);
      char lv[32]; if (lim) snprintf(lv, sizeof lv, "%d Hz", lim); else snprintf(lv, sizeof lv, "none (the default)");
      LOG("[vkn] pace: frame rate limit %s (DM_PRESENT_MAX_HZ=%s%s; the gear's row, live through PaceVote.setCap), DM_PRESENT_UNEVEN=%d, DM_VK_NATIVE_LIMIT_TIMING=%d "
          "(%s); the game's speed stays real time (the uncapped tick range)",
          lv, le ? le : "unset", atomic_load(&g_lim_live) ? ", a live value came first" : "", g_uneven, g_ltiming,
          g_ltiming ? "desired display times on the vsync grid while the limit holds the frames" : "the wait alone, no desired display times");
      if (lim) LOG("[vkn] pace: frame rate limit %d Hz: a whole fraction of the screen's refresh (30 / 60 on 120 Hz, 45 / 90 on 90 Hz), else %s%s", lim,
                   g_uneven ? "the limit itself (uneven)" : "the largest whole fraction below it (even)", g_level ? "; DM_VK_NATIVE_PACE=1: ignored (the HLE window's period)" : ""); }
    return 0;
}

// [fps-limit 3.12] the acquire under the gear's limit: our own clock and sleep until the texture's slot + one period
static void lim_acquire(win_t *o, int idx) {
    lim_sync(o);
    if (!atomic_load_explicit(&g_lim, RLX)) return;
    const uint64_t now = l_now();
    uint64_t at = nvn_pace_avail(o->avail, idx);
    if (at > now + g_max_ns) {   // (never by construction, as below)
        const uint64_t n = atomic_fetch_add_explicit(&c_clamps, 1, RLX);
        if (n < 4) LOG(RED "[vkn] pace: window texture %d may be acquired only in %.1f ms (limit period %.2f ms): clamped to %llu ms", idx, (at - now) / 1e6,
                       atomic_load_explicit(&g_period, RLX) / 1e6, (unsigned long long)(g_max_ns / 1000000ull));
        at = now + g_max_ns;
    }
    const uint64_t w = l_wait(o, at, now);
    if (w) { atomic_fetch_add_explicit(&c_sleeps, 1, RLX); atomic_fetch_add_explicit(&c_sleep_ns, w, RLX); }
}
// [fps-limit 3.12] the present under the gear's limit: the slot, avail[idx], the presenter's period while the limit holds the frames
static uint64_t lim_present(win_t *o, int idx) {
    lim_sync(o);
    const int lim = atomic_load_explicit(&g_lim, RLX);
    if (!lim) {
        if (g_lwas) { g_lwas = 0; atomic_store_explicit(&g_period, 0, RLX); if (dm_present_period_set) dm_present_period_set(0); }   // back to no limit: no desired times
        return 0;
    }
    const double scr = l_screen_hz(), hz = nvn_pace_limit_hz(scr, lim, g_uneven);
    const uint64_t period = hz > 0 ? (uint64_t)(1e9 / hz + 0.5) : 0, now = l_now();
    int miss = 0;
    if (period && o->pace) {   // later than its slot (as above: less than a period late keeps the phase, a period or more restarts it)
        const uint64_t slot = o->pace + period;
        if (now > slot) { miss = 1; atomic_fetch_add_explicit(&c_miss, 1, RLX); if (now - slot >= period) atomic_fetch_add_explicit(&c_resync, 1, RLX); }
    }
    g_lhist = g_lhist << 1 | (uint32_t)miss;
    const int held = 16 - __builtin_popcount(g_lhist & 0xffffu), timed = g_ltiming && held >= 12;   // the limit holds the frames: <= 4 of 16 late
    const uint64_t s = nvn_pace_present(&o->pace, o->avail, idx, now, period);
    atomic_store_explicit(&g_period, period, RLX); atomic_store_explicit(&g_lheld, held, RLX);
    atomic_store_explicit(&g_lhz_milli, (uint64_t)(hz * 1000 + 0.5), RLX); atomic_store_explicit(&g_lscr_milli, (uint64_t)(scr * 1000 + 0.5), RLX);
    atomic_fetch_add_explicit(&c_paced, 1, RLX); atomic_fetch_add_explicit(&c_lpres, 1, RLX);
    if (timed) atomic_fetch_add_explicit(&c_ltimed, 1, RLX);
    if (dm_present_period_set) dm_present_period_set(timed ? period / 1e9 : 0);   // the presenter's desired display times (vulkan_present.cpp pace)
    g_lwas = 1;
    return s;
}

void etr_vkn_pace_acquire(win_t *o, int idx) {
    if (!g_inst) return;
    atomic_fetch_add_explicit(&c_acq, 1, RLX);
    if (!g_level) { lim_acquire(o, idx); return; }   // [fps-limit 3.12]
    if (!g_have) return;
    const uint64_t now = r_now();
    uint64_t at = nvn_pace_avail(o->avail, idx);
    if (at > now + g_max_ns) {   // (never by construction: a slot is at most one period ahead, avail one more)
        const uint64_t n = atomic_fetch_add_explicit(&c_clamps, 1, RLX);
        if (n < 4) LOG(RED "[vkn] pace: window texture %d may be acquired only in %.1f ms (period %.2f ms): clamped to %llu ms", idx, (at - now) / 1e6,
                       atomic_load_explicit(&g_period, RLX) / 1e6, (unsigned long long)(g_max_ns / 1000000ull));
        at = now + g_max_ns;
    }
    const uint64_t w = r_wait(o, at, now);   // the HLE's wait (sleep until at; detclock: its own rule)
    if (w) { atomic_fetch_add_explicit(&c_sleeps, 1, RLX); atomic_fetch_add_explicit(&c_sleep_ns, w, RLX); }
}

uint64_t etr_vkn_pace_present(win_t *o, int idx) {
    if (!g_inst) return 0;
    atomic_fetch_add_explicit(&c_pres, 1, RLX);
    if (!g_level) return lim_present(o, idx);   // [fps-limit 3.12] (no limit: nothing, as before)
    if (!g_have) return 0;
    const uint64_t period = r_period(o, 1), now = r_now();
    if (period && o->pace) {   // later than its slot (nvn_pace: late by less than a period keeps the phase, a period or more restarts it)
        const uint64_t slot = o->pace + period;
        if (now > slot) { atomic_fetch_add_explicit(&c_miss, 1, RLX); if (now - slot >= period) atomic_fetch_add_explicit(&c_resync, 1, RLX); }
    }
    const uint64_t s = nvn_pace_present(&o->pace, o->avail, idx, now, period);
    atomic_store_explicit(&g_period, period, RLX);
    atomic_fetch_add_explicit(&c_paced, 1, RLX);
    if (dm_present_period_set) dm_present_period_set(period / 1e9);   // DM_FRAME_PACING's desired display time, the ADPF target
    return s;
}

void etr_vkn_pace_feed(win_t *o, uint64_t slot, int shown) {
    (void)o;
    if (!g_inst || !dm_nvn_present_feed) return;
    atomic_fetch_add_explicit(&c_feeds, 1, RLX);
    double a = 0, b = 0; int have = 0;
    if (shown && dm_vk_presented_counts && dm_vk_presented_pair) {   // the present 8 back (as the HLE: the display timing has arrived by then)
        uint64_t n = 0, nd = 0; dm_vk_presented_counts(&n, &nd);
        if (n > 9) {
            const int src = dm_vk_presented_pair(n - 8, &a, &b);
            have = src > 0;
            const double ivms = (a - b) * 1e3;
            if (have && ivms > 0 && ivms < 1000) {   // [fps-limit 3.12] the evenness census (every mode: the base run without a limit too)
                const uint64_t us = (uint64_t)(ivms * 1000 + 0.5), per = atomic_load_explicit(&g_period, RLX);
                atomic_fetch_add_explicit(&c_iv_n, 1, RLX); atomic_fetch_add_explicit(&c_iv_sum, us, RLX); atomic_fetch_add_explicit(&c_iv_sq, us * us, RLX);
                if (src == 2) atomic_fetch_add_explicit(&c_iv_dn, 1, RLX);
                if (per && (us * 1000 > per ? us * 1000 - per : per - us * 1000) < 1000000ull) atomic_fetch_add_explicit(&c_iv_on, 1, RLX);
                uint64_t m = atomic_load_explicit(&c_iv_max, RLX);
                while (us > m && !atomic_compare_exchange_weak_explicit(&c_iv_max, &m, us, RLX, RLX)) {}
            }
            atomic_fetch_add_explicit(src == 2 ? &c_iv_disp : src == 1 ? &c_iv_cpu : &c_iv_none, 1, RLX);
        }
    }
    double g = -1.0;
    if (vkn_mprof_gpu_last) { const uint64_t gn = vkn_mprof_gpu_last(&g); if (!gn || gn == g_gpu_n) g = -1.0; else { g_gpu_n = gn; atomic_fetch_add_explicit(&c_gpu, 1, RLX); } }
    if (etr_vkn_frame_cpu_last && dm_frame_cpu_feed) {   // [fps 29.11] (kind 0: the waits of the frame threads are taken out)
        double c = -1.0; const uint64_t cn = etr_vkn_frame_cpu_last(&c);
        if (cn && cn != g_cpu_n && c >= 0) { g_cpu_n = cn; ETR_NU_TIMED(ETR_NU_CPU_FEED, dm_frame_cpu_feed(c, 0)); }
    }
    ETR_NU_TIMED(ETR_NU_PRESENT_FEED, dm_nvn_present_feed(slot, (g_level && g_have) || (!g_level && g_lwas) ? atomic_load_explicit(&g_period, RLX) : 0, have, a, b, g));   // [fps-limit 3.12] the limit's period; [7.3] counted
}

void etr_vkn_pace_stats_get(etr_vkn_pace_stats *s) {
    s->acquires = atomic_load(&c_acq); s->sleeps = atomic_load(&c_sleeps); s->sleep_ns = atomic_load(&c_sleep_ns); s->clamps = atomic_load(&c_clamps);
    s->presents = atomic_load(&c_pres); s->paced = atomic_load(&c_paced); s->misses = atomic_load(&c_miss); s->resyncs = atomic_load(&c_resync);
    s->feeds = atomic_load(&c_feeds); s->iv_disp = atomic_load(&c_iv_disp); s->iv_cpu = atomic_load(&c_iv_cpu); s->iv_none = atomic_load(&c_iv_none);
    s->gpu = atomic_load(&c_gpu); s->period_ns = atomic_load(&g_period);
    s->limit_hz = atomic_load(&g_lim); s->lim_presents = atomic_load(&c_lpres); s->lim_timed = atomic_load(&c_ltimed); s->lim_changes = atomic_load(&c_lchg);   // [fps-limit 3.12]
    s->lim_rate_mhz = atomic_load(&g_lhz_milli); s->lim_screen_mhz = atomic_load(&g_lscr_milli); s->lim_held = atomic_load(&g_lheld);
}

void etr_vkn_pace_census(void) {
    if (!g_inst) return;
    static etr_vkn_pace_stats p; static uint64_t plate;
    etr_vkn_pace_stats s; etr_vkn_pace_stats_get(&s);
    const uint64_t t = mono_ns(), pt = g_census_t;
    const uint64_t late = dm_present_late_count ? dm_present_late_count() : 0;
    if (s.presents == p.presents && s.acquires == p.acquires) { g_census_t = t; return; }
    const double secs = pt && t > pt ? (t - pt) / 1e9 : 0.0, dp = (double)(s.presents - p.presents);
    LOG("%s[vkn] pace/10s: presents %llu (%.1f a second), paced %llu; paced sleeps %llu (%.1f ms, %.2f ms a frame); period %.2f ms (%.1f Hz); "
        "misses %llu (later than their slot; resyncs %llu), clamped waits %llu; presented intervals: display %llu, CPU %llu, none %llu; GPU times fed %llu; "
        "the presenter's late presents %llu; DM_VK_NATIVE_PACE=%d", s.clamps != p.clamps ? RED : "",
        (unsigned long long)(s.presents - p.presents), secs > 0 ? dp / secs : 0.0, (unsigned long long)(s.paced - p.paced), (unsigned long long)(s.sleeps - p.sleeps),
        (s.sleep_ns - p.sleep_ns) / 1e6, dp > 0 ? (s.sleep_ns - p.sleep_ns) / 1e6 / dp : 0.0, s.period_ns / 1e6, s.period_ns ? 1e9 / (double)s.period_ns : 0.0,
        (unsigned long long)(s.misses - p.misses), (unsigned long long)(s.resyncs - p.resyncs), (unsigned long long)(s.clamps - p.clamps),
        (unsigned long long)(s.iv_disp - p.iv_disp), (unsigned long long)(s.iv_cpu - p.iv_cpu), (unsigned long long)(s.iv_none - p.iv_none),
        (unsigned long long)(s.gpu - p.gpu), (unsigned long long)(late - plate), g_level);
    {   // [fps-limit 3.12] the presented intervals of this window: mean, spread (standard deviation), the longest, on the limit's period
        const uint64_t n = atomic_exchange(&c_iv_n, 0), sum = atomic_exchange(&c_iv_sum, 0), sq = atomic_exchange(&c_iv_sq, 0), mx = atomic_exchange(&c_iv_max, 0),
                       on = atomic_exchange(&c_iv_on, 0), dn = atomic_exchange(&c_iv_dn, 0);
        if (n) {
            const double mean = (double)sum / (double)n, var = (double)sq / (double)n - mean * mean;
            LOG("[vkn] pace/10s: presented intervals %llu (display times %llu): mean %.2f ms, spread %.2f ms, longest %.1f ms; on the limit's period (+-1 ms) %llu%s",
                (unsigned long long)n, (unsigned long long)dn, mean / 1000.0, var > 0 ? sqrt(var) / 1000.0 : 0.0, mx / 1000.0, (unsigned long long)on,
                s.limit_hz ? "" : " (no limit)");
        }
    }
    if (s.limit_hz || s.lim_presents != p.lim_presents || s.lim_changes != p.lim_changes)   // [fps-limit 3.12]
        LOG("[vkn] pace/10s: frame rate limit %d Hz -> %.2f Hz (screen %.2f Hz%s), held %d of the last 16 presents, presents under it %llu (with a desired display time %llu), "
            "changes %llu; DM_PRESENT_UNEVEN=%d DM_VK_NATIVE_LIMIT_TIMING=%d", s.limit_hz, s.lim_rate_mhz / 1000.0, s.lim_screen_mhz / 1000.0,
            s.limit_hz && s.lim_rate_mhz && (s.lim_rate_mhz + 500) / 1000 != (uint64_t)s.limit_hz ? ", not a whole multiple of the limit: the mode is not there (yet)" : "",
            s.lim_held, (unsigned long long)(s.lim_presents - p.lim_presents), (unsigned long long)(s.lim_timed - p.lim_timed),
            (unsigned long long)(s.lim_changes - p.lim_changes), g_uneven, g_ltiming);
    p = s; g_census_t = t; plate = late;
}
#endif
