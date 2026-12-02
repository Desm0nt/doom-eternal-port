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
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <stdatomic.h>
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

static int g_level = 0, g_inst, g_have;   // [owner 26.11] default 0: uncapped
static uint64_t g_max_ns = 250000000ull;
static etr_vkn_pace_ops g_test;   // host tests
static _Atomic uint64_t c_acq, c_sleeps, c_sleep_ns, c_clamps, c_pres, c_paced, c_miss, c_resync, c_feeds, c_iv_disp, c_iv_cpu, c_iv_none, c_gpu, g_period;
static uint64_t g_census_t;   // the last census (monotonic ns)
static uint64_t g_gpu_n;   // the profiler's completed frames already fed (the presenting thread)
static uint64_t g_cpu_n;   // [fps 29.11] the same for the frame's CPU time

static uint64_t r_now(void) { return g_test.now ? g_test.now() : dm_nvn_pace_now ? (ETR_NU_E(ETR_NU_PACE_NOW), dm_nvn_pace_now()) : 0; }
static uint64_t r_wait(win_t *o, uint64_t at, uint64_t now) { return g_test.wait ? g_test.wait(o, at, now) : dm_nvn_pace_acquire ? (ETR_NU_E(ETR_NU_PACE_WAIT), dm_nvn_pace_acquire((NVNwindow *)o, at, now)) : 0; }
static uint64_t r_period(const win_t *o, int tick) { return g_test.period ? g_test.period(o, tick) : dm_nvn_pace_period ? (ETR_NU_E(ETR_NU_PACE_PERIOD), dm_nvn_pace_period((const NVNwindow *)o, tick)) : 0; }
static int have_ops(void) { return (g_test.now && g_test.wait && g_test.period) || (dm_nvn_pace_now && dm_nvn_pace_acquire && dm_nvn_pace_period); }

void etr_vkn_pace_test_ops(const etr_vkn_pace_ops *ops) { if (ops) g_test = *ops; else memset(&g_test, 0, sizeof g_test); g_have = have_ops(); }
int etr_vkn_pace_level(void) { return g_level; }

static uint64_t mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? atoi(e) : d; }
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
    return 0;
}

void etr_vkn_pace_acquire(win_t *o, int idx) {
    if (!g_inst) return;
    atomic_fetch_add_explicit(&c_acq, 1, RLX);
    if (!g_level || !g_have) return;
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
    if (!g_level || !g_have) return 0;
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
            atomic_fetch_add_explicit(src == 2 ? &c_iv_disp : src == 1 ? &c_iv_cpu : &c_iv_none, 1, RLX);
        }
    }
    double g = -1.0;
    if (vkn_mprof_gpu_last) { const uint64_t gn = vkn_mprof_gpu_last(&g); if (!gn || gn == g_gpu_n) g = -1.0; else { g_gpu_n = gn; atomic_fetch_add_explicit(&c_gpu, 1, RLX); } }
    if (etr_vkn_frame_cpu_last && dm_frame_cpu_feed) {   // [fps 29.11] (kind 0: the waits of the frame threads are taken out)
        double c = -1.0; const uint64_t cn = etr_vkn_frame_cpu_last(&c);
        if (cn && cn != g_cpu_n && c >= 0) { g_cpu_n = cn; ETR_NU_TIMED(ETR_NU_CPU_FEED, dm_frame_cpu_feed(c, 0)); }
    }
    ETR_NU_TIMED(ETR_NU_PRESENT_FEED, dm_nvn_present_feed(slot, g_level && g_have ? atomic_load_explicit(&g_period, RLX) : 0, have, a, b, g));   // [7.3] counted
}

void etr_vkn_pace_stats_get(etr_vkn_pace_stats *s) {
    s->acquires = atomic_load(&c_acq); s->sleeps = atomic_load(&c_sleeps); s->sleep_ns = atomic_load(&c_sleep_ns); s->clamps = atomic_load(&c_clamps);
    s->presents = atomic_load(&c_pres); s->paced = atomic_load(&c_paced); s->misses = atomic_load(&c_miss); s->resyncs = atomic_load(&c_resync);
    s->feeds = atomic_load(&c_feeds); s->iv_disp = atomic_load(&c_iv_disp); s->iv_cpu = atomic_load(&c_iv_cpu); s->iv_none = atomic_load(&c_iv_none);
    s->gpu = atomic_load(&c_gpu); s->period_ns = atomic_load(&g_period);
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
    p = s; g_census_t = t; plate = late;
}
#endif
