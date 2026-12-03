// Android performance plumbing for the presents: CPU performance hints (ADPF), thermal status, and the display refresh-rate vote.
// - ADPF (APerformanceHint, Android 13; resolved with dlsym so older systems still load): the frame's work is reported against the game's
//   present period (dm_present_period, the pacing tier hle_nvn.c picked), so the CPU governor raises clocks before a frame runs late instead
//   of after. The work of a frame is the largest CPU time any thread of the session spent between two presents (per-thread CPU clocks): a wall
//   interval would include the pacer's idle wait and ask for clocks the frame does not need (the same reasoning as hle_nvn.c pace_adapt_tick).
//   Every 300 presents the threads that used at least 15% of a core join the session (up to 5 besides the presenting one; Android 14
//   APerformanceHint_setThreads), the idle ones leave. Android 15 also gets the frame's GPU time (reportActualWorkDuration2) when the
//   Vulkan backend measures it (xbg_recent_gpu_ms).
// - Thermal (AThermal, Android 11/12): the status is followed with a listener, logged with the headroom, and returned by dm_thermal_now()
//   (hle_nvn.c's perf summary). At SEVERE or worse the window's frame-rate vote drops to the lowest rate that is a multiple of the game's
//   rate and >= 60 Hz (a 120 Hz panel costs power the 30 / 60 fps game does not use); it returns to the marker vote at MODERATE or better.
// - Display rate: the vote vulkan_present.cpp makes at surface creation (marker gfx-frame-rate, default 120 Hz) is re-applied here whenever the
//   window or the wanted rate changes, with ANativeWindow_setFrameRateWithChangeStrategy(ONLY_IF_SEAMLESS) where available (Android 12), so a
//   thermal step never blanks the screen for a mode switch.
// - [pace-vote] (port-common/modules/pace-vote, KB PNH-C05 / PNH-C03; rules adapted from peanuts-native 85eeb7a (igawa6), GPL-3.0-or-later):
//   - ADPF target = the period of the frame cap the player / the game chose (dm_pace_cap_hz, hle_nvn.c: 60 -> 16.67 ms, eco 30 -> 33.33), never
//     shorter than one screen refresh (DM_ADPF_TARGET=game, default). The old rule min(present period, DM_ADPF_BUDGET_MS) let a game that
//     the adaptive tier (DM_PACE_ADAPT) dropped to 30 aim at 33.3 ms: the clocks were held right under 30. DM_ADPF_TARGET=old: the old rule.
//   - the window's frame-rate vote: 60 Hz for a cap of 30 (and 20 / 15 / 12 / 10: whole fractions of 60) where the display has a 60 Hz
//     mode; every other cap (60, above, uncapped) keeps the marker (120), the owner's rule of 26.11 (pace_vote.h pv_vote_hz). Followed live
//     (eco_fps), held at its highest for DM_VOTE_HOLD_MS (5000) before it goes down, re-applied every 5 s (a new surface votes the marker in
//     vulkan_present.cpp). PaceVote.java asks the window for the display mode of that rate while the activity is in front. DM_VOTE_HZ=max:
//     the marker vote, no mode request (old).
//   - [ETERNAL] DM_VK_NATIVE=1 (route B) is uncapped (owner 26.11: no frame cap, no tier lowering): dm_pace_cap_hz is 0 there, so the vote
//     stays the marker and the target the shortest present period, at most 16.67 ms (no period at =1: 16.67, as the old rule gave). Nothing
//     here caps or paces a frame: only the hint's target and the display's rate vote.
//   - [ETERNAL fps-limit 3.12] the gear's limit on route B (owner 3.12; host/hle_etr_vkn_pace.c paces it): dm_pace_cap_hz = the limit (target =
//     its period; 30 votes 60 Hz by the rule above), and a limit that is not a whole fraction of the marker (45, 90) votes the lowest display
//     mode at a whole multiple of it (90 Hz; gfx/nvn/nvn_pace.h nvn_pace_limit_vote_hz), which PaceVote.java then asks the window for. The
//     live limit (PaceVote.setCap -> nativeSetCap -> nvn_present_cap_set) moves the vote at the next present.
// Switches (env file): DM_NO_ADPF=1 no hint session; DM_THERMAL_VOTE=0 keep the marker vote whatever the temperature; [pace-vote] DM_ADPF_TARGET=game
// (old), DM_VOTE_HZ=cap (max), DM_VOTE_HOLD_MS=5000.
// [ETERNAL][cpu-pin] ADPF A/B variants, all off by default (the return code of every call is logged):
//   DM_ADPF_ONLY_XLAT=1   the session holds only the nvn-translate tid (dm_pin_translator_tid) and the 300-present thread scan is skipped;
//   DM_ADPF_POWER_EFF=0|1 APerformanceHint_setPreferPowerEfficiency(session, false|true) (Android 15, dlsym);
//   DM_ADPF_TARGET_MS=<ms>|auto  target work duration: a fixed value, or "auto" = the mean frame work of the last 60 reports (the 16.67 ms present
//                         period is far below the real 45-120 ms, so the HAL sees every frame as a miss);
//   DM_ADPF_CONFIG=1      create the session with ASessionCreationConfig / APerformanceHint_createSessionUsingConfig (Android 16, dlsym; falls back to
//                         the old call), with DM_ADPF_GRAPHICS=1 also marking it a graphics pipeline and binding the window as native surface.
// [ETERNAL][adpf] 2026-11-05 (perfetto: nvn-translate busy 89% while the X4 averaged 1378 MHz under a 2246 MHz cap; the hint session was open but
// its effect was never visible). Defaults now:
//   - target = min(present period, frame budget DM_ADPF_BUDGET_MS, default 33.33 = the Switch's 30 fps): the old target followed the pacer's tier,
//     so when slow frames pushed the tier to 41.67 / 50 ms the hint relaxed with it and asked for less clock exactly when the game was late (a
//     feedback trap). DM_ADPF_TARGET_MS=period is the old behaviour; <ms> fixed; auto as before. Target changes are sent at most every 2 s.
//   - reports: the return code of every report is counted (ok / with GPU time / failed + last errno); EPIPE (session lost) closes the session and
//     re-opens it after 5 s (at most 8 times). A frame longer than 1 s, or longer than 250 ms with < 25% CPU, is a hold (load, pause) and is
//     not reported (was: every interval >= 250 ms, which dropped every slow level frame at 2-4 fps).
//   - members: re-scanned every DM_ADPF_SCAN_MS (5000; was every 300 presents = 20-150 s at level fps), only the game's threads (the Java UI
//     thread, RenderThread, binder, audio, JIT, GC and our idle helpers are never members), join at >= 15% of a core, leave after two scans
//     below 5%; the presenting thread, nvn-translate and dm-record are always members; at most DM_ADPF_MAX_THREADS (6) tids.
//   - DM_ADPF_POWER_EFF default 0: setPreferPowerEfficiency(false) is called once (Android 15; -1 = do not call).
//   - DM_ADPF_DIAG_MS (10000; 0 = off): "[perf] ADPF 10s:" line with the report counters, work vs target, each member's name / last cpu /
//     uclamp.min (from /proc/self/task/<tid>/sched when the kernel exposes it: the HAL boosts a session by raising its threads' uclamp.min) and
//     every cpufreq policy's scaling_min / cur / max (a perf-lock style HAL raises scaling_min instead). Shows whether HyperOS acts on the hints.
//   - DM_ADPF_CONFIG=1 (Android 16 config API) stays opt-in; its setters' return codes are no longer trusted (the session is judged by the
//     create call); DM_ADPF_SURFACE=1 binds the window (only with DM_ADPF_GRAPHICS=1). isFeatureSupported is logged whenever it exists.
// Hook: dm_aperf_present(window, frame_rate_vote) once per present on the presenting thread (vulkan_present.cpp present(), before
// vkQueuePresentKHR); dm_aperf_start() once at boot (jni_android.c).
// Portions ported from nx2android (https://github.com/seedds/nx2android) nxnative/dm/android/perf_android.c (ADPF session, thread scan),
// Copyright (c) 2026 seedds, MIT License.
#include "../host/dm.h"
#include "touch_android.h"
#include "pace_vote.h"
#include "../gfx/nvn/nvn_pace.h"   // [fps-limit 3.12] nvn_pace_limit_vote_hz
#include "../host/pc.h"   // [pc] report (pace-vote)
#include <android/native_window.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

double dm_present_period(void);   // gfx/vulkan/nvn_vk.c: this present's pacing period (s)
__attribute__((weak)) int dm_pin_translator_tid(void);   // vulkan_present.cpp: tid of the nvn-translate thread (0 before its first submit)
__attribute__((weak)) int dm_record_tid(void);   // vulkan_present.cpp: tid of the dm-record thread (0 unless DM_GFX_RECORD_THREAD=1 started it)
__attribute__((weak)) double xbg_recent_gpu_ms(void);
__attribute__((weak)) double dm_vk_native_gpu_ms(void);   // [ETERNAL 3.14] route B's last frame on the GPU (host/hle_etr_vkn_prof.c); < 0 = none
// [pace-vote] the frame cap the player / the game chose (Hz, 0 = uncapped; hle_nvn.c) and the screen's refresh (Hz, 0 = unknown; nvn_vk.c)
__attribute__((weak)) double dm_pace_cap_hz(void);
__attribute__((weak)) double mtl_display_refresh(void);
__attribute__((weak)) void nvn_present_cap_set(int hz);   // a live gear limit ([fps-limit 3.12] Eternal: host/hle_etr_vkn_pace.c, route B's limit)
__attribute__((weak)) int etr_vkn_pace_limit_hz(void);    // [fps-limit 3.12] route B's gear limit in force (0 = none)

// [ETERNAL apres 3.12] the presenting thread as the hint session sees it: the thread of dm_aperf_present, or the one dm_aperf_present_as names (the
// game thread, when route B's vkQueuePresentKHR runs on vkn_mtf's present thread: DM_VK_NATIVE_APRESENT); set per call, read on that call's thread
static int32_t g_pres_tid;
static int32_t pres_tid(void) { return g_pres_tid > 0 ? g_pres_tid : (int32_t)gettid(); }
// ---------------- ADPF ----------------
typedef struct APerformanceHintManager APerformanceHintManager;
typedef struct APerformanceHintSession APerformanceHintSession;
typedef struct AWorkDuration AWorkDuration;
static struct {
    APerformanceHintManager *(*get)(void);
    APerformanceHintSession *(*create)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
    int (*update)(APerformanceHintSession *, int64_t);
    int (*report)(APerformanceHintSession *, int64_t);
    void (*close)(APerformanceHintSession *);
    int (*set_threads)(APerformanceHintSession *, const int32_t *, size_t);   // Android 14
    AWorkDuration *(*wd_create)(void);                                        // Android 15
    void (*wd_start)(AWorkDuration *, int64_t), (*wd_total)(AWorkDuration *, int64_t), (*wd_cpu)(AWorkDuration *, int64_t), (*wd_gpu)(AWorkDuration *, int64_t);
    int (*report2)(APerformanceHintSession *, AWorkDuration *);
} H;
static APerformanceHintManager *g_hint_mgr;
static APerformanceHintSession *g_hint; static int64_t g_hint_target; static int32_t g_hint_tids[8]; static int g_hint_n;
static uint8_t g_hint_low[8];   // [ETERNAL][adpf] consecutive scans each member spent below 5% of a core
// [ETERNAL][cpu-pin] Android 15 / 16 additions, resolved with dlsym (the build targets android-31). The config setters are declared returning int but
// their results are not trusted (the final API 36 signatures could not be checked against this NDK): the create call decides. setNativeSurfaces takes
// (windows, count, surface controls, count): declared with all five so a 5-argument implementation never reads garbage.
static struct {
    void *(*cfg_create)(void); void (*cfg_release)(void *);
    int (*cfg_tids)(void *, const int32_t *, size_t), (*cfg_target)(void *, int64_t), (*cfg_power)(void *, bool), (*cfg_gfx)(void *, bool);
    int (*cfg_surf)(void *, ANativeWindow **, size_t, void **, size_t);
    int (*create_cfg)(APerformanceHintManager *, void *, APerformanceHintSession **);
    int (*power)(APerformanceHintSession *, bool); bool (*supported)(int);
    int (*max_gfx)(APerformanceHintManager *);
} H2;
static int g_adpf_only_xlat, g_adpf_power = 0, g_adpf_config, g_adpf_gfx, g_adpf_surface, g_adpf_auto, g_adpf_period_mode, g_adpf_max_threads = 6;
static int g_adpf_game = 1;                // [pace-vote] DM_ADPF_TARGET=game (default): the cap's period; old = min(period, budget)
static _Atomic int64_t g_period_min;       // [pace-vote] the shortest present period of this session (ns; 0 = none yet)
static int64_t g_adpf_target_ns, g_adpf_budget_ns = 33333333, g_adpf_scan_ns = 5000000000LL, g_adpf_diag_ns = 10000000000LL;
static AWorkDuration *g_wd;
static ANativeWindow *g_hint_window;
// [ETERNAL][adpf] report counters (presenting thread only), printed by the 10 s diagnostic line
static struct { unsigned ok, ok2, fail2, fail, lost, reopened; int last_err; int64_t wsum, wmax; unsigned wn; } g_rep;
static int64_t g_hint_reopen_at; static int64_t g_hint_last_update;

static int64_t perf_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec; }
// CPU time of any thread of this process: the kernel's per-thread CPU clock id (MAKE_THREAD_CPUCLOCK(tid, CPUCLOCK_SCHED)).
static int64_t thread_cpu_ns(int32_t tid) {
    clockid_t c = (clockid_t)(((uint32_t)~(uint32_t)tid << 3) | 6u); struct timespec ts;
    if (clock_gettime(c, &ts)) return -1;
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}
// /proc/self/task/<tid>/stat: comm, utime + stime (clock ticks), the CPU it last ran on (field 39) (from DOOM 2016's r2 perf_android.c)
typedef struct { uint64_t ticks; int cpu; char comm[16]; } tstat_t;
static int task_stat(int tid, tstat_t *o) {
    char p[64], b[1024]; snprintf(p, sizeof p, "/proc/self/task/%d/stat", tid);
    o->ticks = 0; o->cpu = -1; o->comm[0] = 0;
    int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) return -1;
    ssize_t n = read(fd, b, sizeof b - 1); close(fd); if (n <= 0) return -1;
    b[n] = 0;
    char *l = strchr(b, '('), *r = strrchr(b, ')'); if (!l || !r || r < l) return -1;
    size_t cl = (size_t)(r - l - 1); if (cl > 15) cl = 15;
    memcpy(o->comm, l + 1, cl); o->comm[cl] = 0;
    unsigned long long ut = 0, st = 0; int field = 2;
    for (char *t = r + 1; *t; t++) if (*t == ' ') { field++;
        if (field == 14) ut = strtoull(t + 1, NULL, 10); else if (field == 15) st = strtoull(t + 1, NULL, 10);
        else if (field == 39) { o->cpu = atoi(t + 1); break; } }
    o->ticks = ut + st; return 0;
}

static void adpf_cfg_read(void) {
    const char *e;
    g_adpf_only_xlat = (e = getenv("DM_ADPF_ONLY_XLAT")) && atoi(e) != 0;
    if ((e = getenv("DM_ADPF_POWER_EFF")) && *e) g_adpf_power = atoi(e) < 0 ? -1 : atoi(e) != 0;
    g_adpf_config = (e = getenv("DM_ADPF_CONFIG")) && atoi(e) != 0; g_adpf_gfx = (e = getenv("DM_ADPF_GRAPHICS")) && atoi(e) != 0;
    g_adpf_surface = (e = getenv("DM_ADPF_SURFACE")) && atoi(e) != 0;
    if ((e = getenv("DM_ADPF_TARGET_MS")) && *e) {
        if (!strcmp(e, "auto")) g_adpf_auto = 1; else if (!strcmp(e, "period")) g_adpf_period_mode = 1;
        else if (atof(e) > 0.5 && atof(e) < 500) g_adpf_target_ns = (int64_t)(atof(e) * 1e6);
    }
    if ((e = getenv("DM_ADPF_BUDGET_MS")) && *e && atof(e) > 0.5 && atof(e) < 500) g_adpf_budget_ns = (int64_t)(atof(e) * 1e6);
    if ((e = getenv("DM_ADPF_TARGET")) && *e) g_adpf_game = strcmp(e, "old") != 0 && strcmp(e, "0") != 0;
    if ((e = getenv("DM_ADPF_SCAN_MS")) && *e && atoi(e) >= 500) g_adpf_scan_ns = (int64_t)atoi(e) * 1000000;
    if ((e = getenv("DM_ADPF_DIAG_MS")) && *e) g_adpf_diag_ns = (int64_t)(atoi(e) > 0 ? atoi(e) : 0) * 1000000;
    if ((e = getenv("DM_ADPF_MAX_THREADS")) && *e) { int v = atoi(e); g_adpf_max_threads = v < 1 ? 1 : v > 8 ? 8 : v; }
    LOG("[perf] ADPF switches: DM_ADPF_TARGET=%s DM_ADPF_TARGET_MS=%s DM_ADPF_BUDGET_MS=%.2f DM_ADPF_POWER_EFF=%d DM_ADPF_SCAN_MS=%lld DM_ADPF_MAX_THREADS=%d DM_ADPF_DIAG_MS=%lld"
        " DM_ADPF_ONLY_XLAT=%d DM_ADPF_CONFIG=%d DM_ADPF_GRAPHICS=%d DM_ADPF_SURFACE=%d",
        g_adpf_game ? dm_pace_cap_hz ? "game (cap period)" : "game (no cap hook: shortest period)" : "old (min(period, budget))",
        g_adpf_auto ? "auto" : g_adpf_period_mode ? "period" : g_adpf_target_ns ? "fixed" : "unset", g_adpf_budget_ns / 1e6, g_adpf_power,
        (long long)(g_adpf_scan_ns / 1000000), g_adpf_max_threads, (long long)(g_adpf_diag_ns / 1000000), g_adpf_only_xlat, g_adpf_config, g_adpf_gfx, g_adpf_surface);
}
// The target the session gets for a present period p (ns): fixed / auto value, the period itself, [pace-vote] the period of the game's
// cap (DM_ADPF_TARGET=game, default; pace_vote.h pv_adpf_target_ns), or the period capped at the frame budget (DM_ADPF_TARGET=old).
static double cap_hz_now(void) { return dm_pace_cap_hz ? dm_pace_cap_hz() : 0; }
static double screen_hz_now(void) { return mtl_display_refresh ? mtl_display_refresh() : 0; }
static int64_t adpf_target(int64_t p) {
    if (g_adpf_target_ns) return g_adpf_target_ns;
    if (g_adpf_period_mode) return p;
    if (g_adpf_game) return pv_adpf_target_ns(cap_hz_now(), screen_hz_now(), atomic_load(&g_period_min));
    return p < g_adpf_budget_ns ? p : g_adpf_budget_ns;
}
static void hint_create(int64_t target) {
    ANativeWindow *w = g_hint_window;
    if (g_adpf_config && H2.cfg_create && H2.create_cfg && H2.cfg_tids && H2.cfg_target) {
        void *c = H2.cfg_create(); int rc = -1, gfx = 0, surf = 0;
        if (c) {
            H2.cfg_tids(c, g_hint_tids, (size_t)g_hint_n); H2.cfg_target(c, target);
            if (g_adpf_power >= 0 && H2.cfg_power) H2.cfg_power(c, g_adpf_power != 0);
            if (g_adpf_gfx && H2.cfg_gfx) { H2.cfg_gfx(c, true); gfx = 1; if (g_adpf_surface && w && H2.cfg_surf) { H2.cfg_surf(c, &w, 1, NULL, 0); surf = 1; } }
            APerformanceHintSession *sess = NULL; rc = H2.create_cfg(g_hint_mgr, c, &sess); if (rc == 0 && sess) g_hint = sess;
            if (H2.cfg_release) H2.cfg_release(c);
        }
        LOG("[perf] ADPF createSessionUsingConfig (graphics %d, surface %d, %d threads) -> rc %d, session %s", gfx, surf, g_hint_n, rc, g_hint ? "open" : "none (falling back to createSession)");
    }
    if (!g_hint) g_hint = H.create(g_hint_mgr, g_hint_tids, (size_t)g_hint_n, target);
    g_hint_target = target; g_hint_last_update = perf_now();
    if (g_hint && g_adpf_power >= 0 && H2.power) { int r = H2.power(g_hint, g_adpf_power != 0); LOG("[perf] ADPF setPreferPowerEfficiency(%s) -> %d", g_adpf_power ? "true" : "false", r); }
}
static void hint_init(int64_t period, ANativeWindow *w) {
    static int tried; if (tried) return; tried = 1;
    if (getenv("DM_NO_ADPF")) { LOG("[perf] DM_NO_ADPF: CPU hints off"); return; }
    void *lib = dlopen("libandroid.so", RTLD_NOW); if (!lib) return;
    H.get = dlsym(lib, "APerformanceHint_getManager"); H.create = dlsym(lib, "APerformanceHint_createSession");
    H.update = dlsym(lib, "APerformanceHint_updateTargetWorkDuration"); H.report = dlsym(lib, "APerformanceHint_reportActualWorkDuration");
    H.close = dlsym(lib, "APerformanceHint_closeSession"); H.set_threads = dlsym(lib, "APerformanceHint_setThreads");
    H.wd_create = dlsym(lib, "AWorkDuration_create"); H.wd_start = dlsym(lib, "AWorkDuration_setWorkPeriodStartTimestampNanos");
    H.wd_total = dlsym(lib, "AWorkDuration_setActualTotalDurationNanos"); H.wd_cpu = dlsym(lib, "AWorkDuration_setActualCpuDurationNanos");
    H.wd_gpu = dlsym(lib, "AWorkDuration_setActualGpuDurationNanos"); H.report2 = dlsym(lib, "APerformanceHint_reportActualWorkDuration2");
    if (!H.get || !H.create || !H.report) { LOG("[perf] no APerformanceHint on this Android: CPU hints off"); return; }
    adpf_cfg_read();
    const int64_t target = adpf_target(period);
    H2.cfg_create = dlsym(lib, "ASessionCreationConfig_create"); H2.cfg_release = dlsym(lib, "ASessionCreationConfig_release");
    H2.cfg_tids = dlsym(lib, "ASessionCreationConfig_setTids"); H2.cfg_target = dlsym(lib, "ASessionCreationConfig_setTargetWorkDurationNanos");
    H2.cfg_power = dlsym(lib, "ASessionCreationConfig_setPreferPowerEfficiency"); H2.cfg_gfx = dlsym(lib, "ASessionCreationConfig_setGraphicsPipeline");
    H2.cfg_surf = dlsym(lib, "ASessionCreationConfig_setNativeSurfaces"); H2.create_cfg = dlsym(lib, "APerformanceHint_createSessionUsingConfig");
    H2.power = dlsym(lib, "APerformanceHint_setPreferPowerEfficiency"); H2.supported = dlsym(lib, "APerformanceHint_isFeatureSupported");
    H2.max_gfx = dlsym(lib, "APerformanceHint_getMaxGraphicsPipelineThreadsCount");
    LOG("[perf] ADPF symbols: setThreads %s, reportActualWorkDuration2 %s, setPreferPowerEfficiency %s, config API %s, isFeatureSupported %s",
        H.set_threads ? "yes" : "no", H.report2 ? "yes" : "no", H2.power ? "yes" : "no", H2.cfg_create && H2.create_cfg ? "yes" : "no", H2.supported ? "yes" : "no");
    g_hint_mgr = H.get(); if (!g_hint_mgr) { LOG("[perf] ADPF: APerformanceHint_getManager returned NULL: CPU hints off"); return; }
    if (H2.supported) { char l[128]; size_t o = 0; for (int f = 0; f < 6; f++) o += (size_t)snprintf(l + o, sizeof l - o, " %d:%d", f, (int)H2.supported(f)); LOG("[perf] ADPF isFeatureSupported (NDK order: sessions, power efficiency, surface binding, graphics pipeline, auto cpu, auto gpu):%s", l); }
    if (g_adpf_gfx && H2.max_gfx) { int mx = H2.max_gfx(g_hint_mgr); LOG("[perf] ADPF graphics pipeline thread limit %d", mx); if (mx > 0 && mx < g_adpf_max_threads) g_adpf_max_threads = mx; }
    g_hint_tids[0] = (int32_t)pres_tid(); g_hint_n = 1;
    if (g_adpf_only_xlat) { int t = dm_pin_translator_tid ? dm_pin_translator_tid() : 0; if (t > 0) g_hint_tids[0] = t; LOG("[perf] ADPF session thread: nvn-translate tid %d (presenting tid %d)", g_hint_tids[0], (int)pres_tid()); }
    else { int t = dm_pin_translator_tid ? dm_pin_translator_tid() : 0; if (t > 0 && t != g_hint_tids[0] && g_adpf_max_threads > 1) g_hint_tids[g_hint_n++] = t; }   // nvn-translate from the start
    g_hint_window = w;
    hint_create(target);
    if (g_hint && H.wd_create && H.wd_start && H.wd_total && H.wd_cpu && H.wd_gpu && H.report2) g_wd = H.wd_create();
    LOG("[perf] ADPF session %s (target %.2f ms: %s, period %.2f, cap %.0f Hz, screen %.1f Hz, budget %.2f, threads %d%s%s%s)", g_hint ? "open" : "refused", target / 1e6,
        g_adpf_target_ns ? "fixed" : g_adpf_period_mode ? "period" : g_adpf_game ? "cap period (DM_ADPF_TARGET=game)" : "min(period, budget)",
        period / 1e6, cap_hz_now(), screen_hz_now(), g_adpf_budget_ns / 1e6, g_hint_n,
        H.set_threads ? ", threads join by load" : "", g_wd ? ", GPU time reported" : "", g_adpf_only_xlat ? ", translator only" : "");
}
// EPIPE from a report: the system dropped the session (binder death, HAL restart). Close it and open a new one 5 s later (at most 8 times).
static void hint_lost(int64_t now) {
    if (!g_hint) return;
    if (H.close) H.close(g_hint);
    g_hint = NULL; g_rep.lost++;
    g_hint_reopen_at = g_rep.lost <= 8 ? now + 5000000000LL : 0;
    LOG("[perf] ADPF session lost (EPIPE, %u so far): %s", g_rep.lost, g_hint_reopen_at ? "re-opening in 5 s" : "giving up");
}
// [ETERNAL][adpf] Which threads may join by load: the game's (guest threads, unnamed: they carry the process name) and our own frame threads; never
// the Java UI thread (tid = pid), the platform's threads or our idle / diagnostic helpers, whose load is not the frame's.
static int adpf_thread_ok(int tid, const char *comm) {
    if (tid == (int)getpid()) return 0;
    static const char *const deny[] = {"RenderThread", "binder:", "HwBinder:", "AudioTrack", "AAudio", "Jit thread", "HeapTaskDaemon", "hwuiTask",
        "blastAsyncWork", "FinalizerDaemon", "FinalizerWatchd", "ReferenceQueueD", "Signal Catcher", "Profile Saver", "perfetto", "queued-work",
        "GPU completion", "ADB-JDWP", "dm-sensors", "dm-ctl", "pin-trace", "dm-crumbs", "dm-lifecycle", "dm-java-input", "haptics", "dm-listw",
        "dm-prep", "dm-hold", "dm-l3mem", "dm-csched"};
    for (size_t i = 0; i < sizeof deny / sizeof deny[0]; i++) if (!strncmp(comm, deny[i], strlen(deny[i]))) return 0;
    return 1;
}
// The other threads that do frame work: the presenting thread is the Vulkan backend's, the game's main thread (simulation) and its job workers
// set the pace as much (nx2android: without them the main thread stayed on mid cores and its bursts made long frames).
// [ETERNAL][adpf] Every DM_ADPF_SCAN_MS: the presenting thread, nvn-translate and dm-record are always members; the other members stay unless they
// spent < 5% of a core on two scans in a row; free places go to the busiest allowed threads with >= 15% of a core (DOOM 2016 r2 DM_ADPF_HYST).
static void hint_threads_scan(int32_t self) {
    static struct { int tid; uint64_t ticks; } prev[512]; static int np; static int64_t last;
    int64_t now = perf_now(); double secs = last ? (now - last) / 1e9 : 0; last = now;
    DIR *d = opendir("/proc/self/task"); if (!d) return;
    static struct { int tid; uint64_t used, u; int was, ok; char comm[16]; } cur[512]; int nc = 0; struct dirent *e;
    while ((e = readdir(d)) && nc < 512) { int tid = atoi(e->d_name); if (tid <= 0) continue;
        tstat_t ts; task_stat(tid, &ts); cur[nc].tid = tid; cur[nc].used = ts.ticks; memcpy(cur[nc].comm, ts.comm, sizeof ts.comm); nc++; }
    closedir(d);
    for (int i = 0; i < nc; i++) {
        uint64_t was = 0; for (int j = 0; j < np; j++) if (prev[j].tid == cur[i].tid) { was = prev[j].ticks; break; }
        cur[i].was = was != 0; cur[i].u = cur[i].used > was ? cur[i].used - was : 0; cur[i].ok = adpf_thread_ok(cur[i].tid, cur[i].comm);
    }
    np = 0; for (int i = 0; i < nc; i++) { prev[np].tid = cur[i].tid; prev[np].ticks = cur[i].used; np++; }
    long hz = sysconf(_SC_CLK_TCK); double tick_s = secs * (double)(hz > 0 ? hz : 100), need = 0.15 * tick_s, low = 0.05 * tick_s;
    int max = g_adpf_max_threads; if (max > 8) max = 8;
    int32_t pick[8]; uint8_t plow[8] = {0}; int npick = 0; pick[npick++] = self;
    #define ALIVE(t) ({ int _a = 0; for (int _i = 0; _i < nc; _i++) _a |= cur[_i].tid == (t); _a; })
    #define TAKEN(t) ({ int _k = 0; for (int _j = 0; _j < npick; _j++) _k |= pick[_j] == (t); _k; })
    int xt = dm_pin_translator_tid ? dm_pin_translator_tid() : 0, rt = dm_record_tid ? dm_record_tid() : 0;
    if (xt > 0 && npick < max && !TAKEN(xt) && ALIVE(xt)) pick[npick++] = xt;
    if (rt > 0 && npick < max && !TAKEN(rt) && ALIVE(rt)) pick[npick++] = rt;
    if (secs > 0) {
        for (int m = 0; m < g_hint_n && npick < max; m++) {   // members stay unless idle on two scans in a row
            int tid = g_hint_tids[m], k = -1; if (TAKEN(tid)) continue;
            for (int i = 0; i < nc; i++) if (cur[i].tid == tid) { k = i; break; }
            if (k < 0 || !cur[k].ok) continue;   // the thread ended
            int l = cur[k].u < low ? g_hint_low[m] + 1 : 0;
            if (l >= 2) continue;
            plow[npick] = (uint8_t)l; pick[npick++] = tid;
        }
        while (npick < max) {   // the busiest first
            int best = -1; uint64_t bu = 0;
            for (int i = 0; i < nc; i++) {
                if (!cur[i].ok || !cur[i].was || TAKEN(cur[i].tid)) continue;
                if (cur[i].u >= need && cur[i].u > bu) { bu = cur[i].u; best = i; }
            }
            if (best < 0) break;
            pick[npick++] = cur[best].tid;
        }
    }
    #undef ALIVE
    #undef TAKEN
    if (!g_hint || !H.set_threads) return;
    int same = npick == g_hint_n;
    for (int i = 0; same && i < npick; i++) { int in = 0; for (int j = 0; j < g_hint_n; j++) in |= g_hint_tids[j] == pick[i]; same = in; }
    if (same) { for (int i = 0; i < npick; i++) for (int j = 0; j < g_hint_n; j++) if (g_hint_tids[j] == pick[i]) g_hint_low[j] = plow[i]; return; }
    int r = H.set_threads(g_hint, pick, (size_t)npick);
    if (r) { static unsigned told; if (told++ < 8) LOG("[perf] ADPF: the session refused %d threads (rc %d)", npick, r); if (r == EPIPE) hint_lost(now); return; }
    memcpy(g_hint_tids, pick, sizeof(int32_t) * (size_t)npick); memcpy(g_hint_low, plow, (size_t)npick); g_hint_n = npick;
    char l[320]; size_t o = 0;
    for (int i = 0; i < npick && o < sizeof l; i++) { const char *nm = "?"; for (int k = 0; k < nc; k++) if (cur[k].tid == pick[i]) { nm = cur[k].comm; break; }
        o += (size_t)snprintf(l + o, sizeof l - o, " %d:%s", pick[i], nm); }
    LOG("[perf] ADPF session threads:%s", l);
}
// The session threads' CPU time since the previous present: the largest one is the frame's work (the critical path's CPU share).
static int64_t g_tid_cpu[8]; static int32_t g_tid_seen[8];
static int64_t frame_cpu_work(void) {
    int64_t worst = 0;
    for (int i = 0; i < g_hint_n; i++) {
        int64_t c = thread_cpu_ns(g_hint_tids[i]);
        if (c < 0) { g_tid_seen[i] = 0; continue; }   // the thread ended: the next scan drops it
        if (g_tid_seen[i] == g_hint_tids[i] && c > g_tid_cpu[i] && c - g_tid_cpu[i] > worst) worst = c - g_tid_cpu[i];
        g_tid_cpu[i] = c; g_tid_seen[i] = g_hint_tids[i];
    }
    return worst;
}
// [ETERNAL][adpf] DM_ADPF_DIAG_MS: does the system act on the hints? A boosting HAL either raises the session threads' uclamp.min (AOSP / Pixel
// ADPF: /proc/self/task/<tid>/sched shows it when the kernel has CONFIG_SCHED_DEBUG + uclamp) or takes a perf lock that raises a cluster's
// scaling_min_freq. File reads only (no sched_getattr: the app seccomp policy is not known to allow it).
static int uclamp_of(int tid, int *umin, int *eff) {
    char p[64], b[4096]; snprintf(p, sizeof p, "/proc/self/task/%d/sched", tid); *umin = *eff = -1;
    int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) return -1;
    ssize_t n = read(fd, b, sizeof b - 1); close(fd); if (n <= 0) return -1; b[n] = 0;
    for (char *s = b; s && *s; s = strchr(s, '\n'), s = s ? s + 1 : NULL) {
        char *c = strchr(s, ':'); if (!c) continue;
        if (!strncmp(s, "uclamp.min", 10)) *umin = atoi(c + 1); else if (!strncmp(s, "effective uclamp.min", 20)) *eff = atoi(c + 1);
    }
    return *umin >= 0 ? 0 : -1;
}
static int read_khz(const char *path) { char b[32]; int fd = open(path, O_RDONLY | O_CLOEXEC); if (fd < 0) return -1; ssize_t r = read(fd, b, sizeof b - 1); close(fd); if (r <= 0) return -1; b[r] = 0; return atoi(b); }
static void adpf_diag(int64_t now, int64_t target) {
    static int64_t last; if (!g_adpf_diag_ns || (last && now - last < g_adpf_diag_ns)) return;
    if (!last) { last = now; return; }
    double secs = (now - last) / 1e9; last = now;
    char l[1024]; size_t o = (size_t)snprintf(l, sizeof l, "[perf] ADPF %.0fs: session %s target %.2f ms; reports ok %u (with GPU time %u, GPU refused %u) failed %u (last rc %d) lost %u;"
        " work mean %.1f / max %.1f ms; threads", secs, g_hint ? "open" : "none", target / 1e6, g_rep.ok, g_rep.ok2, g_rep.fail2, g_rep.fail, g_rep.last_err, g_rep.lost,
        g_rep.wn ? g_rep.wsum / g_rep.wn / 1e6 : 0.0, g_rep.wmax / 1e6);
    for (int i = 0; i < g_hint_n && o < sizeof l; i++) {
        tstat_t ts; int um, ue; task_stat(g_hint_tids[i], &ts); uclamp_of(g_hint_tids[i], &um, &ue);
        o += (size_t)snprintf(l + o, sizeof l - o, " %d:%s@cpu%d", g_hint_tids[i], ts.comm[0] ? ts.comm : "?", ts.cpu);
        if (um >= 0 && o < sizeof l) o += (size_t)snprintf(l + o, sizeof l - o, " uclamp.min %d/eff %d", um, ue);
    }
    if (o < sizeof l) o += (size_t)snprintf(l + o, sizeof l - o, "; policies MHz min/cur/max:");
    for (int p = 0; p < 16 && o < sizeof l; p++) {
        char path[96]; snprintf(path, sizeof path, "/sys/devices/system/cpu/cpufreq/policy%d/scaling_cur_freq", p);
        int cur = read_khz(path); if (cur < 0) continue;
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpufreq/policy%d/scaling_min_freq", p); int mn = read_khz(path);
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpufreq/policy%d/scaling_max_freq", p); int mx = read_khz(path);
        o += (size_t)snprintf(l + o, sizeof l - o, " p%d %d/%d/%d", p, mn > 0 ? mn / 1000 : -1, cur / 1000, mx > 0 ? mx / 1000 : -1);
    }
    LOG("%s", l);
    g_rep.ok = g_rep.ok2 = g_rep.fail2 = g_rep.fail = 0; g_rep.wsum = g_rep.wmax = 0; g_rep.wn = 0;   // per window (lost / last rc are totals)
}

// ---------------- thermal ----------------
typedef struct AThermalManager AThermalManager;
static struct {
    AThermalManager *(*acquire)(void);
    int (*status)(AThermalManager *);
    int (*listen)(AThermalManager *, void (*)(void *, int), void *);
    float (*headroom)(AThermalManager *, int);
} T;
static AThermalManager *g_thermal; static _Atomic int g_tstatus = -1;
enum { TH_NONE, TH_LIGHT, TH_MODERATE, TH_SEVERE, TH_CRITICAL, TH_EMERGENCY, TH_SHUTDOWN };
static const char *th_name(int s) { static const char *n[] = {"none", "light", "moderate", "severe", "critical", "emergency", "shutdown"}; return s >= 0 && s <= 6 ? n[s] : "unknown"; }
static void thermal_changed(void *data, int status) {   // a binder thread of the system's
    (void)data;
    int old = atomic_exchange(&g_tstatus, status);
    if (old != status) {
        float h = T.headroom && g_thermal ? T.headroom(g_thermal, 10) : NAN;   // forecast 10 s ahead; NaN when asked too often
        LOG("[perf] thermal status %s -> %s (headroom in 10 s %.2f)", th_name(old), th_name(status), (double)h);
    }
}
int dm_thermal_now(void) { return atomic_load(&g_tstatus); }   // strong over hle_nvn.c's weak default (-1): the perf summary's thermal column
void dm_aperf_start(void) {
    static int done; if (done) return; done = 1;
    void *lib = dlopen("libandroid.so", RTLD_NOW); if (!lib) return;
    T.acquire = dlsym(lib, "AThermal_acquireManager"); T.status = dlsym(lib, "AThermal_getCurrentThermalStatus");
    T.listen = dlsym(lib, "AThermal_registerThermalStatusListener"); T.headroom = dlsym(lib, "AThermal_getThermalHeadroom");
    if (!T.acquire || !T.status) { LOG("[perf] no AThermal on this Android: thermal status unknown"); return; }
    g_thermal = T.acquire(); if (!g_thermal) return;
    atomic_store(&g_tstatus, T.status(g_thermal));
    if (T.listen && T.listen(g_thermal, thermal_changed, NULL)) LOG("[perf] thermal listener refused: status read at start only");
    LOG("[perf] thermal status at start: %s", th_name(atomic_load(&g_tstatus)));
}

// ---------------- display rate vote ----------------
static int32_t (*g_set_rate)(ANativeWindow *, float, int8_t);
static int32_t (*g_set_rate2)(ANativeWindow *, float, int8_t, int8_t);   // Android 12: with a change strategy
// [pace-vote] the display's refresh rates at its current resolution (PaceVote.java hands them over twice a second, UI thread) and the vote
// for its mode request (milli-Hz; -1 = DM_VOTE_HZ=max: no request)
static float g_modes[16]; static _Atomic int g_nmodes; static _Atomic int g_pv_want_mhz;
static int vote_cap_mode(void) {   // DM_VOTE_HZ=cap (default): the vote follows the frame cap; max (or 0): the marker as before
    static _Atomic int v = -1; int r = atomic_load(&v); if (r >= 0) return r;
    const char *e = getenv("DM_VOTE_HZ"); r = !(e && (!strcmp(e, "max") || !strcmp(e, "0")));
    atomic_store(&v, r);
    LOG("[perf] DM_VOTE_HZ=%s: %s", r ? "cap" : "max", r ? "the window votes 60 Hz for a cap of 30 / 20 / 15 (a 60 Hz mode), the marker for every other cap" : "the marker vote (old)");
    return r;
}
static int64_t vote_hold_ns(void) {
    static int64_t v = -1; if (v >= 0) return v;
    const char *e = getenv("DM_VOTE_HOLD_MS"); v = e && *e && atoi(e) >= 0 ? (int64_t)atoi(e) * 1000000 : 5000000000LL;
    return v;
}
static int modes_now(float *m) { int n = atomic_load(&g_nmodes); if (n > 16) n = 16; if (n > 0) memcpy(m, g_modes, (size_t)n * sizeof *m); return n; }
static float vote_for(float marker, double period, double *cap_out) {
    if (marker <= 0) return 0;   // marker gfx-frame-rate = 0: no vote at all
    static int thermal_vote = -1; if (thermal_vote < 0) { const char *e = getenv("DM_THERMAL_VOTE"); thermal_vote = !(e && !atoi(e)); }
    static int hot; int s = atomic_load(&g_tstatus);
    if (s >= TH_SEVERE) hot = 1; else if (s >= 0 && s <= TH_MODERATE) hot = 0;
    float base = marker;
    if (vote_cap_mode()) {   // [pace-vote] the cap's display rate (pace_vote.h pv_vote_hz); a port without a cap hook: the present rate
        double cap = dm_pace_cap_hz ? dm_pace_cap_hz() : period > 0 ? 1 / period : 0;
        float m[16]; int n = modes_now(m);
        base = pv_vote_hz(cap, m, n, marker); *cap_out = cap;
        if (etr_vkn_pace_limit_hz) { const int lim = etr_vkn_pace_limit_hz(); if (lim > 0) base = nvn_pace_limit_vote_hz(lim, m, n, marker, base); }   // [fps-limit 3.12] 45 / 90 -> 90 Hz
    }
    if (!thermal_vote || !hot) return base;
    return pv_thermal_hz(base, period);   // the lowest multiple of the game's rate that is at least 60 Hz
}
static void vote(ANativeWindow *w, float hz, double cap, int log) {
    static int resolved; if (!resolved) { resolved = 1; void *lib = dlopen("libnativewindow.so", RTLD_NOW);
        if (lib) { g_set_rate = dlsym(lib, "ANativeWindow_setFrameRate"); g_set_rate2 = dlsym(lib, "ANativeWindow_setFrameRateWithChangeStrategy"); } }
    int r = g_set_rate2 ? g_set_rate2(w, hz, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT, 0 /* ONLY_IF_SEAMLESS */)
          : g_set_rate ? g_set_rate(w, hz, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT) : -1;
    if (!log) return;
    if (cap < 0) { LOG("[perf] window frame-rate vote %.0f Hz%s (thermal %s)", (double)hz, r ? " refused" : "", th_name(atomic_load(&g_tstatus))); return; }
    char ml[128] = ""; float m[16]; int n = modes_now(m); size_t o = 0;
    for (int i = 0; i < n && o < sizeof ml; i++) o += (size_t)snprintf(ml + o, sizeof ml - o, "%s%.2f", i ? " " : "", (double)m[i]);
    LOG("[perf] window frame-rate vote %.0f Hz%s (cap %.0f Hz, DM_VOTE_HZ=cap; modes %s; thermal %s)", (double)hz, r ? " refused" : "", cap,
        n ? ml : "not known yet", th_name(atomic_load(&g_tstatus)));
}
// Per present: the vote for this window, sent again when the window or the rate changes, [pace-vote] and every 5 s in cap mode (a surface
// made again votes the marker in vulkan_present.cpp create_surface, maybe on the same ANativeWindow pointer).
static void pace_vote_tick(ANativeWindow *w, float marker, double period, int64_t t) {
    static ANativeWindow *voted_w; static float voted; static int64_t voted_t; static pv_hold_t hold;
    double cap = -1; const int capm = vote_cap_mode();
    float want = vote_for(marker, period, &cap);
    if (capm) want = pv_hold(&hold, want, t, vote_hold_ns());   // up at once, down after DM_VOTE_HOLD_MS at the lower rate
    { const char *e = getenv("DM_ADPF_TARGET"); const int game = !(e && (!strcmp(e, "old") || !strcmp(e, "0")));
      pc_note("pace-vote", capm || game, "vote %s, ADPF target %s, cap hook %s; PNH-C03 / PNH-C05", capm ? "DM_VOTE_HZ=cap" : "DM_VOTE_HZ=max",
              game ? "game" : "old (DM_ADPF_TARGET=old)", dm_pace_cap_hz ? "yes" : "no (the present rate)"); }
    atomic_store(&g_pv_want_mhz, capm ? (int)lroundf(want * 1000) : -1);
    if (!w || want <= 0) return;
    const int changed = w != voted_w || fabsf(want - voted) > 0.5f;
    if (changed || (capm && t - voted_t >= 5000000000LL)) { vote(w, want, capm ? cap : -1, changed); voted_w = w; voted = want; voted_t = t; }
}
// [pace-vote] PaceVote.java: the modes in, the vote out (Hz; 0 = no request, < 0 = off: DM_VOTE_HZ=max); a line in boot.log; the gear's limit.
JNIEXPORT jfloat JNICALL Java_com_xiaoboluo_d2r_PaceVote_nativeVote(JNIEnv *env, jclass cls, jfloatArray modes) {
    (void)cls;
    if (modes) {
        jsize n = (*env)->GetArrayLength(env, modes); if (n > 16) n = 16;
        float m[16]; if (n > 0) { (*env)->GetFloatArrayRegion(env, modes, 0, n, m); memcpy(g_modes, m, (size_t)n * sizeof *m); }
        atomic_store(&g_nmodes, n > 0 ? (int)n : 0);
    }
    int v = atomic_load(&g_pv_want_mhz);
    return v < 0 ? -1.0f : v / 1000.0f;
}
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_PaceVote_nativeNote(JNIEnv *env, jclass cls, jstring s) {
    (void)cls; const char *c = s ? (*env)->GetStringUTFChars(env, s, NULL) : NULL;
    LOG("[perf] pace-vote (java): %s", c ? c : "?");
    if (c) (*env)->ReleaseStringUTFChars(env, s, c);
}
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_PaceVote_nativeSetCap(JNIEnv *env, jclass cls, jint hz) {
    (void)env; (void)cls;
    if (nvn_present_cap_set) nvn_present_cap_set((int)hz);
    else LOG("[perf] pace-vote: frame rate limit %d from the gear: this tree has no live limit (next start)", (int)hz);
}

// ---------------- [ETERNAL][measure] cpufreq / kgsl sysfs readings ----------------
// A0 of the 2026-11-02 perf research: the level is CPU-bound on the nvn-translate thread, and whether that thread runs on a prime core at full clock
// (or the GPU is held down by the governor) was unmeasured (the Apple cycle counters behind "平均主频" read 0 here). Two cheap sources:
// - dm_cpu_cur_khz(cpu): cpufreq/scaling_cur_freq of that core, re-read at most once a second per core (cached; -1 = unreadable, logged once). hle_nvn.c
//   weights it by the translator's CPU time per submit (tsummary "翻译线程" line) and prints it as the main thread's average clock.
// - once a second, on the presenting thread: kgsl gpuclk, devfreq cur_freq, gpu_busy_percentage (fallback gpubusy) and the current clock of every
//   cpufreq cluster leader; dm_sysfs_window() hands the window's average / min / max to hle_nvn.c's 300-frame summary and starts a new window.
// Cost: ~12 open/read/close a second. DM_SYSFS_STATS=0 turns the once-a-second reads off (the per-core cache stays).
static _Atomic int g_cpu_khz[16]; static _Atomic int64_t g_cpu_khz_t[16]; static _Atomic int g_cpu_bad;
static int sysfs_read(const char *path, char *buf, size_t n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC); if (fd < 0) return -errno;
    ssize_t r = read(fd, buf, n - 1); int e = errno; close(fd); if (r < 0) return -e; buf[r] = 0; return (int)r;
}
static int cpu_khz_read(int cpu) {
    char p[96], b[32]; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", cpu);
    int r = sysfs_read(p, b, sizeof b);
    if (r <= 0) { if (!atomic_exchange(&g_cpu_bad, 1)) LOG("[perf] cpufreq: %s unreadable (errno %d): clocks stay unknown", p, -r); return -1; }
    return atoi(b);
}
int dm_cpu_cur_khz(int cpu) {
    if (cpu < 0 || cpu >= 16) return -1;
    int64_t now = perf_now(), t = atomic_load_explicit(&g_cpu_khz_t[cpu], memory_order_relaxed);
    if (t && now - t < 1000000000) return atomic_load_explicit(&g_cpu_khz[cpu], memory_order_relaxed);
    int k = cpu_khz_read(cpu); atomic_store_explicit(&g_cpu_khz[cpu], k, memory_order_relaxed); atomic_store_explicit(&g_cpu_khz_t[cpu], now, memory_order_relaxed); return k;
}
static double sysfs_mhz(long long v) { return v > 10000000 ? v / 1e6 : v > 10000 ? v / 1e3 : (double)v; }   // Hz (kgsl), kHz (cpufreq) or MHz
static struct { int on, leaders[16], nlead, gpu_bad[4]; double gsum, gmin, gmax, dsum, bsum, bmax, csum[16], msum[16]; int gn, dn, bn, cn; } S;
static pthread_mutex_t g_sysfs_mu = PTHREAD_MUTEX_INITIALIZER;   // S is written by the presenting thread (sysfs_tick) and read + reset by the game thread's 300-frame summary (dm_sysfs_window)
static void sysfs_tick_locked(int64_t now) {
    static int64_t last; if (S.on < 0 || (last && now - last < 1000000000)) return; last = now;
    char b[64]; long long v;
    if (!S.on) {   // first call: switch, cluster leaders, one log line with what is readable
        const char *e = getenv("DM_SYSFS_STATS"); S.on = !(e && !atoi(e)); LOG("[perf] DM_SYSFS_STATS=%d (once-a-second gpuclk / devfreq / gpu_busy_percentage / cpufreq reads)", S.on);
        if (!S.on) { S.on = -1; return; }
        long n = sysconf(_SC_NPROCESSORS_CONF); if (n < 1) n = 1; if (n > 16) n = 16;
        char l[256]; size_t o = 0;
        for (int c = 0; c < n; c++) {
            char p[96], rb[64]; int lead = 1; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/related_cpus", c);
            if (sysfs_read(p, rb, sizeof rb) > 0) lead = atoi(rb) == c;
            if (lead && S.nlead < 16) S.leaders[S.nlead++] = c;
        }
        for (int i = 0; i < S.nlead && o < sizeof l; i++) {
            char p[96], rb[32]; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", S.leaders[i]);
            o += (size_t)snprintf(l + o, sizeof l - o, " cpu%d(max %d MHz)", S.leaders[i], sysfs_read(p, rb, sizeof rb) > 0 ? atoi(rb) / 1000 : -1);
        }
        LOG("[perf] cpufreq cluster leaders:%s; scaling_cur_freq of cpu0 %d kHz", l, cpu_khz_read(0));
        LOG("[perf] kgsl: gpuclk %s, devfreq/cur_freq %s, gpu_busy_percentage %s, gpubusy %s",
            sysfs_read("/sys/class/kgsl/kgsl-3d0/gpuclk", b, sizeof b) > 0 ? "readable" : "unreadable", sysfs_read("/sys/class/kgsl/kgsl-3d0/devfreq/cur_freq", b, sizeof b) > 0 ? "readable" : "unreadable",
            sysfs_read("/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", b, sizeof b) > 0 ? "readable" : "unreadable", sysfs_read("/sys/class/kgsl/kgsl-3d0/gpubusy", b, sizeof b) > 0 ? "readable" : "unreadable");
        // [ETERNAL] HyperOS denies kgsl to untrusted_app (SELinux): every denied read is an avc audit line, so an unreadable node is not tried again.
        S.gpu_bad[0] = sysfs_read("/sys/class/kgsl/kgsl-3d0/gpuclk", b, sizeof b) <= 0; S.gpu_bad[1] = sysfs_read("/sys/class/kgsl/kgsl-3d0/devfreq/cur_freq", b, sizeof b) <= 0;
        // [ETERNAL gpucost] gpu_busy_percentage and gpubusy separately: HyperOS denies the first (one avc line per second before) and allows the second
        S.gpu_bad[2] = sysfs_read("/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", b, sizeof b) <= 0; S.gpu_bad[3] = sysfs_read("/sys/class/kgsl/kgsl-3d0/gpubusy", b, sizeof b) <= 0;
        S.gmin = 1e18;
    }
    if (!S.gpu_bad[0] && sysfs_read("/sys/class/kgsl/kgsl-3d0/gpuclk", b, sizeof b) > 0 && (v = atoll(b)) > 0) { double m = sysfs_mhz(v); S.gsum += m; S.gn++; if (m < S.gmin) S.gmin = m; if (m > S.gmax) S.gmax = m; }
    if (!S.gpu_bad[1] && sysfs_read("/sys/class/kgsl/kgsl-3d0/devfreq/cur_freq", b, sizeof b) > 0 && (v = atoll(b)) > 0) { S.dsum += sysfs_mhz(v); S.dn++; }
    double busy = -1;
    if (!S.gpu_bad[2] && sysfs_read("/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", b, sizeof b) > 0) busy = atof(b);
    else if (!S.gpu_bad[3] && sysfs_read("/sys/class/kgsl/kgsl-3d0/gpubusy", b, sizeof b) > 0) { long long bu = 0, tot = 0; if (sscanf(b, "%lld %lld", &bu, &tot) == 2 && tot > 0) busy = 100.0 * (double)bu / (double)tot; }
    if (busy >= 0) { S.bsum += busy; S.bn++; if (busy > S.bmax) S.bmax = busy; }
    for (int i = 0; i < S.nlead; i++) { int k = cpu_khz_read(S.leaders[i]); if (k > 0) S.csum[i] += k / 1000.0; }
    // [ETERNAL] the cluster's current cap (scaling_max_freq): mi_thermald / power policies lower it below cpuinfo_max_freq for apps it does not treat as games
    for (int i = 0; i < S.nlead; i++) { char p[96]; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", S.leaders[i]); if (sysfs_read(p, b, sizeof b) > 0) S.msum[i] += atoi(b) / 1000.0; }
    S.cn++;
}
static void sysfs_tick(int64_t now) {
    static int64_t wl; if (wl && now - wl < 1000000000) return; wl = now;   // once a second, before taking the lock
    pthread_mutex_lock(&g_sysfs_mu); sysfs_tick_locked(now); pthread_mutex_unlock(&g_sysfs_mu);
}
// The readings since the previous call as one fragment for the 300-frame summary (hle_nvn.c); returns the number of once-a-second samples (0: none / off).
int dm_sysfs_window(char *out, size_t cap) {
    pthread_mutex_lock(&g_sysfs_mu);
    if (S.on <= 0 || !S.cn) { pthread_mutex_unlock(&g_sysfs_mu); if (cap) out[0] = 0; return 0; }
    size_t o = (size_t)snprintf(out, cap, "GPU kgsl gpuclk 平均/最小/最大 %.0f/%.0f/%.0f MHz（%d 次）、devfreq %.0f MHz、忙碌 平均/最大 %.0f/%.0f%%；CPU 簇当前频率（秒采样均值）:",
        S.gn ? S.gsum / S.gn : -1.0, S.gn ? S.gmin : -1.0, S.gn ? S.gmax : -1.0, S.gn, S.dn ? S.dsum / S.dn : -1.0, S.bn ? S.bsum / S.bn : -1.0, S.bn ? S.bmax : -1.0);
    for (int i = 0; i < S.nlead && o < cap; i++) o += (size_t)snprintf(out + o, cap - o, " cpu%d %.0f(上限 %.0f)", S.leaders[i], S.csum[i] / S.cn, S.msum[i] / S.cn);
    int n = S.cn; S.gsum = S.dsum = S.bsum = S.bmax = S.gmax = 0; S.gmin = 1e18; S.gn = S.dn = S.bn = S.cn = 0; memset(S.csum, 0, sizeof S.csum); memset(S.msum, 0, sizeof S.msum); pthread_mutex_unlock(&g_sysfs_mu); return n;
}

// ---------------- per present ----------------
// Performance hints are skipped when DM_ADPF=0 or when the process runs under an ARM translation layer (LDPlayer /
// emulators: libhoudini / libndk_translation bridge these platform calls and crash in them); real devices keep them.
static int g_off_xlat;   // [pace-vote] the hints are off for a translation layer (the vote stays as vulkan_present.cpp made it there)
static int perf_off(void) {
    static int off = -1;
    if (off >= 0) return off;
    const char *e = getenv("DM_ADPF"); off = e && !strcmp(e, "0");
    if (!off) {
        FILE *f = fopen("/proc/self/maps", "r"); char line[512];
        if (f) { while (fgets(line, sizeof line, f)) if (strstr(line, "libhoudini") || strstr(line, "libndk_translation")) { off = 1; g_off_xlat = 1; break; } fclose(f); }
    }
    if (off) LOG("[perf] performance hints off (%s)", e && !strcmp(e, "0") ? "DM_ADPF=0" : "ARM translation layer detected");
    return off;
}
void dm_stall_present(void);   // [anrfix] stall_android.c: the frame stall watch's present clock
void dm_aperf_present_as(ANativeWindow *w, float marker_vote, int tid);
void dm_aperf_present(ANativeWindow *w, float marker_vote) { dm_aperf_present_as(w, marker_vote, 0); }
// [ETERNAL apres 3.12] the same, reported as thread `tid` (0 = the calling thread): the session member, the work clock and the scan see the game
// thread although this runs on the present thread (android/vulkan_present.cpp phase B)
void dm_aperf_present_as(ANativeWindow *w, float marker_vote, int tid) {
    g_pres_tid = tid > 0 ? (int32_t)tid : 0;
    dm_stall_present();
    sysfs_tick(perf_now());   // [ETERNAL][measure] once a second; before perf_off(): plain sysfs reads are safe under a translation layer
    double period = dm_present_period();
    int64_t t = perf_now();
    // [pace-vote] the shortest present period of the session (the ADPF target of a port without a cap hook) and the window's vote, also with
    // the hints off by DM_ADPF=0 (the vote is the display's, not the hint session's)
    if (period > 0.004 && period < 0.2) { int64_t pn = (int64_t)(period * 1e9), m = atomic_load(&g_period_min); if (!m || pn < m) atomic_store(&g_period_min, pn); }
    const int off = perf_off();
    if (!g_off_xlat) pace_vote_tick(w, marker_vote, period, t);
    if (off) return;
    int64_t p = period > 0 && period < 1 ? (int64_t)(period * 1e9) : 16666667;
    hint_init(p, w);
    p = adpf_target(p);   // [ETERNAL][adpf] the hint target: min(period, budget) by default (DM_ADPF_TARGET_MS: fixed / auto / period)
    static unsigned frames; static int64_t prev_t, next_scan;
    // [ETERNAL][adpf] a lost session (EPIPE) is re-opened here, with the current members
    if (!g_hint && g_hint_reopen_at && t >= g_hint_reopen_at && g_hint_mgr) {
        g_hint_reopen_at = 0; hint_create(p); if (g_hint) g_rep.reopened++;
        LOG("[perf] ADPF session re-open %s (%d threads, target %.2f ms)", g_hint ? "ok" : "refused", g_hint_n, p / 1e6);
    }
    if (!g_adpf_only_xlat && (frames++ == 0 || t >= next_scan)) { next_scan = t + g_adpf_scan_ns; hint_threads_scan((int32_t)pres_tid()); }
    if (g_hint) {
        if (!g_hint_n) { g_hint_tids[0] = (int32_t)pres_tid(); g_hint_n = 1; }
        if (g_adpf_only_xlat && !g_hint_tids[0]) g_hint_tids[0] = (int32_t)pres_tid();
        int64_t work = frame_cpu_work(), iv = prev_t ? t - prev_t : 0;
        if (work > iv && iv > 0) work = iv;
        // A hold (load screen, pause menu, background) is not a frame: longer than 1 s, or longer than 250 ms with under 25% CPU. Slow real
        // frames (the level at 2-4 fps) are reported: they are exactly the frames the governor should see.
        const int held = iv <= 0 || iv >= 1000000000 || (iv >= 250000000 && work < iv / 4);
        if (work > 0 && !held) {
            double gms = dm_vk_native_gpu_ms ? dm_vk_native_gpu_ms() : -1; int rc;   // [ETERNAL 3.14] DM_VK_NATIVE=1: our profiler's frame (the translator's is not running)
            if (!(gms > 0)) gms = xbg_recent_gpu_ms ? xbg_recent_gpu_ms() : -1;
            if (g_wd && gms > 0) {
                int64_t g = (int64_t)(gms * 1e6);
                H.wd_start(g_wd, prev_t); H.wd_total(g_wd, work > g ? work : g); H.wd_cpu(g_wd, work); H.wd_gpu(g_wd, g);
                rc = H.report2(g_hint, g_wd);
                if (rc) { g_rep.fail2++; rc = H.report(g_hint, work); } else g_rep.ok2++;
            } else rc = H.report(g_hint, work);
            if (rc) { g_rep.fail++; g_rep.last_err = rc; static unsigned told; if (told++ < 4) LOG("[perf] ADPF report of %.2f ms failed: rc %d (%s)", work / 1e6, rc, strerror(rc));
                if (rc == EPIPE) hint_lost(t); }
            else g_rep.ok++;
            g_rep.wsum += work; g_rep.wn++; if (work > g_rep.wmax) g_rep.wmax = work;
            static int64_t wsum, wmax, asum; static unsigned wn, an; wsum += work; if (work > wmax) wmax = work;
            if (g_adpf_auto && ++an == 60) {   // [ETERNAL][cpu-pin] DM_ADPF_TARGET_MS=auto: the target follows the mean work of the last 60 reports
                int64_t m = (asum + work) / 60; if (m < 1000000) m = 1000000; if (m > 500000000) m = 500000000;
                if (!g_adpf_target_ns || m > g_adpf_target_ns + g_adpf_target_ns / 10 || m < g_adpf_target_ns - g_adpf_target_ns / 10) g_adpf_target_ns = m;
                asum = 0; an = 0;
            } else asum += work;
            if (++wn == 600) { LOG("[perf] ADPF: frame CPU work mean %.1f / max %.1f ms against %.1f ms, thermal %s", wsum / 600 / 1e6, wmax / 1e6, (g_hint_target ? g_hint_target : p) / 1e6, th_name(atomic_load(&g_tstatus))); wsum = wmax = 0; wn = 0; }
        }
        // [ETERNAL][adpf] target changes at most every 2 s (the pacer's tier moves every few seconds; each update is a binder call and a HAL re-tune)
        if (g_hint && p != g_hint_target && H.update && t - g_hint_last_update >= 2000000000LL) {
            int r = H.update(g_hint, p); g_hint_last_update = t;
            if (!r) { g_hint_target = p; static unsigned told; if (told++ < 32) LOG("[perf] ADPF target %.2f ms", p / 1e6); }
            else { LOG("[perf] ADPF target %.2f ms refused: rc %d", p / 1e6, r); if (r == EPIPE) hint_lost(t); }
        }
    }
    if (g_hint_mgr) adpf_diag(t, g_hint_target ? g_hint_target : p);
    prev_t = t;
}
