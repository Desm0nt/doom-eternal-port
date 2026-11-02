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
// Switches (env file): DM_NO_ADPF=1 no hint session; DM_THERMAL_VOTE=0 keep the marker vote whatever the temperature.
// [ETERNAL][cpu-pin] ADPF A/B variants, all off by default (the return code of every call is logged):
//   DM_ADPF_ONLY_XLAT=1   the session holds only the nvn-translate tid (dm_pin_translator_tid) and the 300-present thread scan is skipped;
//   DM_ADPF_POWER_EFF=0|1 APerformanceHint_setPreferPowerEfficiency(session, false|true) (Android 15, dlsym);
//   DM_ADPF_TARGET_MS=<ms>|auto  target work duration: a fixed value, or "auto" = the mean frame work of the last 60 reports (the 16.67 ms present
//                         period is far below the real 45-120 ms, so the HAL sees every frame as a miss);
//   DM_ADPF_CONFIG=1      create the session with ASessionCreationConfig / APerformanceHint_createSessionUsingConfig (Android 16, dlsym; falls back to
//                         the old call), with DM_ADPF_GRAPHICS=1 also marking it a graphics pipeline and binding the window as native surface.
// Hook: dm_aperf_present(window, frame_rate_vote) once per present on the presenting thread (vulkan_present.cpp present(), before
// vkQueuePresentKHR); dm_aperf_start() once at boot (jni_android.c).
// Portions ported from nx2android (https://github.com/seedds/nx2android) nxnative/dm/android/perf_android.c (ADPF session, thread scan),
// Copyright (c) 2026 seedds, MIT License.
#include "../host/dm.h"
#include "touch_android.h"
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

// ---------------- ADPF ----------------
typedef struct APerformanceHintManager APerformanceHintManager;
typedef struct APerformanceHintSession APerformanceHintSession;
typedef struct AWorkDuration AWorkDuration;
static struct {
    APerformanceHintManager *(*get)(void);
    APerformanceHintSession *(*create)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
    int (*update)(APerformanceHintSession *, int64_t);
    int (*report)(APerformanceHintSession *, int64_t);
    int (*set_threads)(APerformanceHintSession *, const int32_t *, size_t);   // Android 14
    AWorkDuration *(*wd_create)(void);                                        // Android 15
    void (*wd_start)(AWorkDuration *, int64_t), (*wd_total)(AWorkDuration *, int64_t), (*wd_cpu)(AWorkDuration *, int64_t), (*wd_gpu)(AWorkDuration *, int64_t);
    int (*report2)(APerformanceHintSession *, AWorkDuration *);
} H;
static APerformanceHintSession *g_hint; static int64_t g_hint_target; static int32_t g_hint_tids[8]; static int g_hint_n;
// [ETERNAL][cpu-pin] Android 15 / 16 additions, resolved with dlsym (the build targets android-31) and only used behind the DM_ADPF_* switches above.
static struct {
    void *(*cfg_create)(void); void (*cfg_release)(void *);
    int (*cfg_tids)(void *, const int32_t *, size_t), (*cfg_target)(void *, int64_t), (*cfg_power)(void *, bool), (*cfg_gfx)(void *, bool), (*cfg_surf)(void *, ANativeWindow **, size_t);
    int (*create_cfg)(APerformanceHintManager *, void *, APerformanceHintSession **);
    int (*power)(APerformanceHintSession *, bool); bool (*supported)(int);
} H2;
static int g_adpf_only_xlat, g_adpf_power = -1, g_adpf_config, g_adpf_gfx, g_adpf_auto; static int64_t g_adpf_target_ns;
static AWorkDuration *g_wd;

static int64_t perf_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec; }
// CPU time of any thread of this process: the kernel's per-thread CPU clock id (MAKE_THREAD_CPUCLOCK(tid, CPUCLOCK_SCHED)).
static int64_t thread_cpu_ns(int32_t tid) {
    clockid_t c = (clockid_t)(((uint32_t)~(uint32_t)tid << 3) | 6u); struct timespec ts;
    if (clock_gettime(c, &ts)) return -1;
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void hint_init(int64_t target, ANativeWindow *w) {
    static int tried; if (tried) return; tried = 1;
    if (getenv("DM_NO_ADPF")) { LOG("[perf] DM_NO_ADPF: CPU hints off"); return; }
    void *lib = dlopen("libandroid.so", RTLD_NOW); if (!lib) return;
    H.get = dlsym(lib, "APerformanceHint_getManager"); H.create = dlsym(lib, "APerformanceHint_createSession");
    H.update = dlsym(lib, "APerformanceHint_updateTargetWorkDuration"); H.report = dlsym(lib, "APerformanceHint_reportActualWorkDuration");
    H.set_threads = dlsym(lib, "APerformanceHint_setThreads");
    H.wd_create = dlsym(lib, "AWorkDuration_create"); H.wd_start = dlsym(lib, "AWorkDuration_setWorkPeriodStartTimestampNanos");
    H.wd_total = dlsym(lib, "AWorkDuration_setActualTotalDurationNanos"); H.wd_cpu = dlsym(lib, "AWorkDuration_setActualCpuDurationNanos");
    H.wd_gpu = dlsym(lib, "AWorkDuration_setActualGpuDurationNanos"); H.report2 = dlsym(lib, "APerformanceHint_reportActualWorkDuration2");
    if (!H.get || !H.create || !H.report) { LOG("[perf] no APerformanceHint on this Android: CPU hints off"); return; }
    APerformanceHintManager *m = H.get(); if (!m) return;
    g_hint_tids[0] = (int32_t)gettid(); g_hint_n = 1;
    {   // [ETERNAL][cpu-pin] A/B variants (all off unless their DM_ADPF_* variable is set)
        const char *e;
        g_adpf_only_xlat = (e = getenv("DM_ADPF_ONLY_XLAT")) && atoi(e) != 0;
        if ((e = getenv("DM_ADPF_POWER_EFF")) && *e) g_adpf_power = atoi(e) != 0;
        g_adpf_config = (e = getenv("DM_ADPF_CONFIG")) && atoi(e) != 0; g_adpf_gfx = (e = getenv("DM_ADPF_GRAPHICS")) && atoi(e) != 0;
        if ((e = getenv("DM_ADPF_TARGET_MS")) && *e) { if (!strcmp(e, "auto")) g_adpf_auto = 1; else if (atof(e) > 0) g_adpf_target_ns = (int64_t)(atof(e) * 1e6); }
        if (g_adpf_target_ns) target = g_adpf_target_ns;
        LOG("[perf] ADPF variants: DM_ADPF_ONLY_XLAT=%d DM_ADPF_POWER_EFF=%d DM_ADPF_TARGET_MS=%s (%.2f ms) DM_ADPF_CONFIG=%d DM_ADPF_GRAPHICS=%d", g_adpf_only_xlat, g_adpf_power,
            g_adpf_auto ? "auto" : g_adpf_target_ns ? "fixed" : "off", g_adpf_target_ns / 1e6, g_adpf_config, g_adpf_gfx);
        if (g_adpf_only_xlat) { int t = dm_pin_translator_tid ? dm_pin_translator_tid() : 0; if (t > 0) g_hint_tids[0] = t; LOG("[perf] ADPF session thread: nvn-translate tid %d (presenting tid %d)", g_hint_tids[0], (int)gettid()); }
        if (g_adpf_config || g_adpf_power >= 0) {
            H2.cfg_create = dlsym(lib, "ASessionCreationConfig_create"); H2.cfg_release = dlsym(lib, "ASessionCreationConfig_release");
            H2.cfg_tids = dlsym(lib, "ASessionCreationConfig_setTids"); H2.cfg_target = dlsym(lib, "ASessionCreationConfig_setTargetWorkDurationNanos");
            H2.cfg_power = dlsym(lib, "ASessionCreationConfig_setPreferPowerEfficiency"); H2.cfg_gfx = dlsym(lib, "ASessionCreationConfig_setGraphicsPipeline");
            H2.cfg_surf = dlsym(lib, "ASessionCreationConfig_setNativeSurfaces"); H2.create_cfg = dlsym(lib, "APerformanceHint_createSessionUsingConfig");
            H2.power = dlsym(lib, "APerformanceHint_setPreferPowerEfficiency"); H2.supported = dlsym(lib, "APerformanceHint_isFeatureSupported");
            LOG("[perf] ADPF symbols: config API %s, setPreferPowerEfficiency %s, isFeatureSupported %s", H2.cfg_create && H2.create_cfg ? "yes" : "no", H2.power ? "yes" : "no", H2.supported ? "yes" : "no");
            if (H2.supported) { char l[128]; size_t o = 0; for (int f = 0; f < 6; f++) o += (size_t)snprintf(l + o, sizeof l - o, " %d:%d", f, (int)H2.supported(f)); LOG("[perf] ADPF isFeatureSupported (NDK order: sessions, power efficiency, surface binding, graphics pipeline, auto cpu, auto gpu):%s", l); }
        }
    }
    if (g_adpf_config && H2.cfg_create && H2.create_cfg && H2.cfg_tids && H2.cfg_target) {
        void *c = H2.cfg_create(); int rt = -1, rg = 0, rp = 0, rs = 0, rc = -1;
        if (c) {
            rt = H2.cfg_tids(c, g_hint_tids, (size_t)g_hint_n); H2.cfg_target(c, target);
            if (g_adpf_power >= 0 && H2.cfg_power) rp = H2.cfg_power(c, g_adpf_power != 0);
            if (g_adpf_gfx && H2.cfg_gfx) { rg = H2.cfg_gfx(c, true); if (w && H2.cfg_surf) rs = H2.cfg_surf(c, &w, 1); }
            if (rt == 0) { APerformanceHintSession *sess = NULL; rc = H2.create_cfg(m, c, &sess); if (rc == 0) g_hint = sess; }
            if (H2.cfg_release) H2.cfg_release(c);
        }
        LOG("[perf] ADPF createSessionUsingConfig: setTids %d, power-eff %d, graphics %d, surfaces %d -> rc %d, session %s%s", rt, rp, rg, rs, rc, g_hint ? "open" : "none", g_hint ? "" : " (falling back to createSession)");
    }
    if (!g_hint) g_hint = H.create(m, g_hint_tids, (size_t)g_hint_n, target);
    g_hint_target = target;
    if (g_hint && g_adpf_power >= 0 && H2.power) { int r = H2.power(g_hint, g_adpf_power != 0); LOG("[perf] ADPF setPreferPowerEfficiency(%s) -> %d", g_adpf_power ? "true" : "false", r); }
    if (g_hint && H.wd_create && H.wd_start && H.wd_total && H.wd_cpu && H.wd_gpu && H.report2) g_wd = H.wd_create();
    LOG("[perf] ADPF session %s (target %.2f ms, thread %d%s%s)", g_hint ? "open" : "refused", target / 1e6, g_hint_tids[0],
        H.set_threads ? ", threads join by load" : "", g_wd ? ", GPU time reported" : "");
}
// The other threads that do frame work: the presenting thread is the Vulkan backend's, the game's main thread (simulation) and its job workers
// set the pace as much. Every 300 presents the threads that used at least 15% of a core since the last look join the session (up to 5 besides
// the presenting one), the ones that went idle leave it (nx2android: without them the main thread stayed on mid cores and its bursts made long frames).
static uint64_t task_ticks(int tid) {
    char p[64], b[512]; snprintf(p, sizeof p, "/proc/self/task/%d/stat", tid);
    FILE *f = fopen(p, "r"); if (!f) return 0;
    size_t n = fread(b, 1, sizeof b - 1, f); fclose(f); b[n] = 0;
    char *c = strrchr(b, ')'); if (!c) return 0;
    unsigned long long ut = 0, st = 0; int field = 2;
    for (char *t = c + 1; *t && field < 15; t++) if (*t == ' ') { field++; if (field == 14) ut = strtoull(t + 1, NULL, 10); else if (field == 15) st = strtoull(t + 1, NULL, 10); }
    return ut + st;
}
static void hint_threads_scan(int32_t self) {
    static struct { int tid; uint64_t ticks; } prev[512]; static int np; static int64_t last;
    int64_t now = perf_now(); double secs = last ? (now - last) / 1e9 : 0; last = now;
    DIR *d = opendir("/proc/self/task"); if (!d) return;
    static struct { int tid; uint64_t used; } cur[512]; int nc = 0; struct dirent *e;
    while ((e = readdir(d)) && nc < 512) { int tid = atoi(e->d_name); if (tid <= 0) continue; cur[nc].tid = tid; cur[nc].used = task_ticks(tid); nc++; }
    closedir(d);
    int32_t pick[8]; int npick = 0; pick[npick++] = self;
    if (secs > 0) {
        long hz = sysconf(_SC_CLK_TCK); double need = 0.15 * secs * (double)(hz > 0 ? hz : 100);
        for (int k = 0; k < 5; k++) {   // the busiest first
            int best = -1; uint64_t bu = 0;
            for (int i = 0; i < nc; i++) {
                if (cur[i].tid == self) continue;
                int taken = 0; for (int j = 0; j < npick; j++) taken |= pick[j] == cur[i].tid;
                if (taken) continue;
                uint64_t was = 0; for (int j = 0; j < np; j++) if (prev[j].tid == cur[i].tid) { was = prev[j].ticks; break; }
                uint64_t u = cur[i].used > was ? cur[i].used - was : 0;
                if (was && u >= need && u > bu) { bu = u; best = i; }
            }
            if (best < 0) break;
            pick[npick++] = cur[best].tid;
        }
    }
    {   // [ETERNAL record-thread] dm-record always joins the session (it is a frame-critical big-core thread, whatever its load share)
        int rt = dm_record_tid ? dm_record_tid() : 0; int in = 0; for (int j = 0; j < npick; j++) in |= pick[j] == rt;
        if (rt > 0 && !in && npick < 8) pick[npick++] = rt;
    }
    np = 0; for (int i = 0; i < nc; i++) { prev[np].tid = cur[i].tid; prev[np].ticks = cur[i].used; np++; }
    if (!g_hint || !H.set_threads) return;
    int same = npick == g_hint_n;
    for (int i = 0; same && i < npick; i++) { int in = 0; for (int j = 0; j < g_hint_n; j++) in |= g_hint_tids[j] == pick[i]; same = in; }
    if (same) return;
    if (H.set_threads(g_hint, pick, (size_t)npick)) { LOG("[perf] ADPF: the session refused threads"); return; }
    memcpy(g_hint_tids, pick, sizeof(int32_t) * (size_t)npick); g_hint_n = npick;
    char l[160]; size_t o = 0; for (int i = 0; i < npick && o < sizeof l; i++) o += (size_t)snprintf(l + o, sizeof l - o, " %d", pick[i]);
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
static float vote_for(float marker, double period) {
    if (marker <= 0) return 0;   // marker gfx-frame-rate = 0: no vote at all
    static int thermal_vote = -1; if (thermal_vote < 0) { const char *e = getenv("DM_THERMAL_VOTE"); thermal_vote = !(e && !atoi(e)); }
    static int hot; int s = atomic_load(&g_tstatus);
    if (s >= TH_SEVERE) hot = 1; else if (s >= 0 && s <= TH_MODERATE) hot = 0;
    if (!thermal_vote || !hot) return marker;
    double fps = period > 0 ? 1 / period : 60; if (fps < 1) fps = 60;
    double v = fps; while (v < 59.5) v += fps;   // the lowest multiple of the game's rate that is at least 60 Hz
    return v < marker ? (float)v : marker;
}
static void vote(ANativeWindow *w, float hz) {
    static int resolved; if (!resolved) { resolved = 1; void *lib = dlopen("libnativewindow.so", RTLD_NOW);
        if (lib) { g_set_rate = dlsym(lib, "ANativeWindow_setFrameRate"); g_set_rate2 = dlsym(lib, "ANativeWindow_setFrameRateWithChangeStrategy"); } }
    int r = g_set_rate2 ? g_set_rate2(w, hz, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT, 0 /* ONLY_IF_SEAMLESS */)
          : g_set_rate ? g_set_rate(w, hz, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT) : -1;
    LOG("[perf] window frame-rate vote %.0f Hz%s (thermal %s)", (double)hz, r ? " refused" : "", th_name(atomic_load(&g_tstatus)));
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
static struct { int on, leaders[16], nlead, gpu_bad[3]; double gsum, gmin, gmax, dsum, bsum, bmax, csum[16], msum[16]; int gn, dn, bn, cn; } S;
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
        S.gpu_bad[2] = sysfs_read("/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", b, sizeof b) <= 0 && sysfs_read("/sys/class/kgsl/kgsl-3d0/gpubusy", b, sizeof b) <= 0;
        S.gmin = 1e18;
    }
    if (!S.gpu_bad[0] && sysfs_read("/sys/class/kgsl/kgsl-3d0/gpuclk", b, sizeof b) > 0 && (v = atoll(b)) > 0) { double m = sysfs_mhz(v); S.gsum += m; S.gn++; if (m < S.gmin) S.gmin = m; if (m > S.gmax) S.gmax = m; }
    if (!S.gpu_bad[1] && sysfs_read("/sys/class/kgsl/kgsl-3d0/devfreq/cur_freq", b, sizeof b) > 0 && (v = atoll(b)) > 0) { S.dsum += sysfs_mhz(v); S.dn++; }
    double busy = -1;
    if (S.gpu_bad[2]) {} else if (sysfs_read("/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", b, sizeof b) > 0) busy = atof(b);
    else if (sysfs_read("/sys/class/kgsl/kgsl-3d0/gpubusy", b, sizeof b) > 0) { long long bu = 0, tot = 0; if (sscanf(b, "%lld %lld", &bu, &tot) == 2 && tot > 0) busy = 100.0 * (double)bu / (double)tot; }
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
static int perf_off(void) {
    static int off = -1;
    if (off >= 0) return off;
    const char *e = getenv("DM_ADPF"); off = e && !strcmp(e, "0");
    if (!off) {
        FILE *f = fopen("/proc/self/maps", "r"); char line[512];
        if (f) { while (fgets(line, sizeof line, f)) if (strstr(line, "libhoudini") || strstr(line, "libndk_translation")) { off = 1; break; } fclose(f); }
    }
    if (off) LOG("[perf] performance hints off (%s)", e && !strcmp(e, "0") ? "DM_ADPF=0" : "ARM translation layer detected");
    return off;
}
void dm_aperf_present(ANativeWindow *w, float marker_vote) {
    sysfs_tick(perf_now());   // [ETERNAL][measure] once a second; before perf_off(): plain sysfs reads are safe under a translation layer
    if (perf_off()) return;
    double period = dm_present_period();
    int64_t p = period > 0 && period < 1 ? (int64_t)(period * 1e9) : 16666667, t = perf_now();
    hint_init(g_adpf_target_ns ? g_adpf_target_ns : p, w);
    if (g_adpf_target_ns) p = g_adpf_target_ns;   // [ETERNAL][cpu-pin] DM_ADPF_TARGET_MS: the hint target (p is only used for it and for the log below)
    static unsigned frames; static int64_t prev_t;
    if (frames++ % 300 == 0 && !g_adpf_only_xlat) hint_threads_scan((int32_t)gettid());
    if (g_hint) {
        if (!g_hint_n) { g_hint_tids[0] = (int32_t)gettid(); g_hint_n = 1; }
        if (g_adpf_only_xlat && !g_hint_tids[0]) g_hint_tids[0] = (int32_t)gettid();
        int64_t work = frame_cpu_work(), iv = prev_t ? t - prev_t : 0;
        if (work > iv && iv > 0) work = iv;
        if (work > 0 && iv > 0 && iv < 250000000) {   // (a longer span: the game was held, by a load, the pause menu or the background)
            double gms = xbg_recent_gpu_ms ? xbg_recent_gpu_ms() : -1;
            if (g_wd && gms > 0) {
                int64_t g = (int64_t)(gms * 1e6);
                H.wd_start(g_wd, prev_t); H.wd_total(g_wd, work > g ? work : g); H.wd_cpu(g_wd, work); H.wd_gpu(g_wd, g);
                if (H.report2(g_hint, g_wd)) H.report(g_hint, work);
            } else H.report(g_hint, work);
            static int64_t wsum, wmax, asum; static unsigned wn, an; wsum += work; if (work > wmax) wmax = work;
            if (g_adpf_auto && ++an == 60) {   // [ETERNAL][cpu-pin] DM_ADPF_TARGET_MS=auto: the target follows the mean work of the last 60 reports
                int64_t m = (asum + work) / 60; if (m < 1000000) m = 1000000; if (m > 500000000) m = 500000000;
                if (!g_adpf_target_ns || m > g_adpf_target_ns + g_adpf_target_ns / 10 || m < g_adpf_target_ns - g_adpf_target_ns / 10) g_adpf_target_ns = m;
                asum = 0; an = 0;
            } else asum += work;
            if (++wn == 600) { LOG("[perf] ADPF: frame CPU work mean %.1f / max %.1f ms against %.1f ms, thermal %s", wsum / 600 / 1e6, wmax / 1e6, (g_hint_target ? g_hint_target : p) / 1e6, th_name(atomic_load(&g_tstatus))); wsum = wmax = 0; wn = 0; }
        }
        if (p != g_hint_target && H.update) { H.update(g_hint, p); g_hint_target = p; LOG("[perf] ADPF target %.2f ms", p / 1e6); }
    }
    prev_t = t;
    static ANativeWindow *voted_w; static float voted;
    float want = vote_for(marker_vote, period);
    if (w && want > 0 && (w != voted_w || fabsf(want - voted) > 0.5f)) { vote(w, want); voted_w = w; voted = want; }
}
