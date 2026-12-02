// [ETERNAL 7.4 3.12] Route B only, and its GPU safe-mode ladder (the rules: hle_etr_safe.h). Owner 3.12: "ideally replace the whole NVN with
// native" - the translator is out of the build (dm/android/CMakeLists.txt DM_WITH_TRANSLATOR=OFF) and the ladder's last rung is route B's
// conservative basics, not DM_VK_NATIVE=0. Players never edit the environment (owner rule): the ladder is automatic, counted by failures.
//
// etr_safe_boot (once; android/jni_android.c host_thread and host/main.c host_preload call it right BEFORE etr_vkn_boot, so before every
// reader of a switch and before the Vulkan device):
//   1. DM_NO_TRANSLATOR (the build has no translator): DM_VK_NATIVE becomes 1 whatever it was (0 / 2 / unset: a red line when set), and
//      DM_VK_NATIVE_NONVN, when set, gets its NOINIT (4) and NOTHREAD (8) bits (nothing to initialise, no translation thread).
//   2. The ladder: <DM_SAFE_DIR>/gfx-safe-mode (DM_SAFE_DIR = the app's files dir, jni nativeStart) + DM_SAFE_MODE -> the step; its rows
//      put into the environment (a key dm/env set is kept: jni dm_env_player). One log line "[safe] ..." (red when a step is on).
//   3. The test switch DM_GFX_FAKE_GPU_CRASH=<s>[:rec|lost|hang] armed (s seconds after this boot), fired by route B's submit
//      (dm/gfx/vkn/vkn_mtf.c calls vkn_safe_fake_submit).
// Counting (once per process, signal-safe: open / read / write / close): xbg_safe_mode_record (the name dm/gfx/vkn calls: vkn_mtf.c on
// VK_ERROR_DEVICE_LOST and on a submit not finished after 5 s) and dm_safe_crash_classify (host/crash.c, in the signal handler: a crash on a
// GPU driver / graphics thread, pc or lr in a GPU driver library, or the rec test). For the app (frontend-common SafeMode.java through JNI):
// xbg_safe_mode_status, xbg_safe_mode_event (the in-process notes: "lost" after a counted device loss).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include "hle_etr_safe.h"
#include "hle_etr_vkn_policy.h"   // etr_vkn_pol_info (weak): the driver class for the status / the marker
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
int dm_env_player(const char *key) __attribute__((weak));   // android/jni_android.c: 1 = dm/env (or the launch environment) set it, 0 = not

static int g_booted, g_step, g_how = ETR_SAFE_OFF, g_count;
static char g_path[512], g_status[2048], g_set[1200];
static etr_safe_marker g_marker;
static _Atomic int g_recorded, g_fake_kind, g_fake_fired;
static _Atomic uint64_t g_fake_at_ns;
static pthread_mutex_t g_ev_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_ev[4][256]; static int g_ev_n;

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void event(const char *kind, const char *detail) {
    pthread_mutex_lock(&g_ev_mu);
    if (g_ev_n < 4) snprintf(g_ev[g_ev_n++], sizeof g_ev[0], "%s\t%s", kind, detail);
    pthread_mutex_unlock(&g_ev_mu);
}

// ---- 1. route B only (a build without the translator)
static void route_b_only(void) {
#ifdef DM_NO_TRANSLATOR
    const char *v = getenv("DM_VK_NATIVE");
    if (!v || strcmp(v, "1")) {
        if (v && *v) LOG(RED "[safe] DM_VK_NATIVE=%s: this build has no NVN translator (DM_WITH_TRANSLATOR=OFF): route B (DM_VK_NATIVE=1) runs", v);
        setenv("DM_VK_NATIVE", "1", 1);
    }
    const char *nv = getenv("DM_VK_NATIVE_NONVN");
    if (nv && *nv) {
        char *end = NULL; const long m = strtol(nv, &end, 0);
        if (end && !*end && m >= 0 && (m & 12) != 12) {
            char b[24]; snprintf(b, sizeof b, "%#lx", m | 12); setenv("DM_VK_NATIVE_NONVN", b, 1);
            LOG(RED "[safe] DM_VK_NATIVE_NONVN=%s: no translator to initialise or to feed in this build: %s (bits 4 + 8 on)", nv, b);
        }
    }
    LOG("[safe] route B only: this build has no NVN translator (DM_WITH_TRANSLATOR=OFF; owner 3.12); the adapter's doors are the null backend");
#endif
}

// ---- 2. the ladder
static void apply(int step) {
    etr_safe_switch sw[ETR_SAFE_ROWS]; const int n = etr_safe_switches(step, sw, ETR_SAFE_ROWS);
    int o = 0, ok = 0; char kept[600]; kept[0] = 0;
    for (int i = 0; i < n; i++) {
        const char *have = getenv(sw[i].key); const int pl = dm_env_player ? dm_env_player(sw[i].key) : -1;
        if (!etr_safe_should_set(have, pl)) { if (ok < (int)sizeof kept - 64) ok += snprintf(kept + ok, sizeof kept - (size_t)ok, " %s=%s", sw[i].key, have ? have : "?"); continue; }
        const int same = have && !strcmp(have, sw[i].value);
        setenv(sw[i].key, sw[i].value, 1);
        if (!same && o < (int)sizeof g_set - 96) o += snprintf(g_set + o, sizeof g_set - (size_t)o, "%s%s=%s%s%s%s", o ? " " : "", sw[i].key, sw[i].value, have ? " (was " : "", have ? have : "", have ? ")" : "");
    }
    if (kept[0]) LOG("[safe] the step's keys dm/env sets are kept:%s", kept);
}
void etr_safe_boot(void);
void etr_safe_boot(void) {
    if (g_booted) return;
    g_booted = 1;
    route_b_only();
    {   const char *d = getenv("DM_SAFE_DIR"); if (!(d && *d)) d = getenv("DM_FILES_DIR");
        if (d && *d) snprintf(g_path, sizeof g_path, "%s/gfx-safe-mode", d); }
    char text[1024] = "";
    if (g_path[0]) { FILE *f = fopen(g_path, "rb"); if (f) { const size_t k = fread(text, 1, sizeof text - 1, f); text[k] = 0; fclose(f); } }
    etr_safe_parse(text, &g_marker);
    g_count = g_marker.count;
    const char *sm = getenv("DM_SAFE_MODE");
    g_step = etr_safe_step(sm, g_count, &g_how);
    if (g_step > 0) apply(g_step);
    if (g_step > 0)
        LOG(RED "[safe] safe mode step %d of 3 (%s; %d graphics failure(s) counted in %s, last: %s; DM_SAFE_MODE=%s): %s. Set: %s", g_step, etr_safe_how_name(g_how), g_count,
            g_path[0] ? g_path : "-", g_marker.why[0] ? g_marker.why : "-", sm && *sm ? sm : "-", etr_safe_step_text(g_step), g_set[0] ? g_set : "nothing new");
    else
        LOG("[safe] safe mode step 0 (%s; %d graphics failure(s) counted in %s%s%s; DM_SAFE_MODE=%s): route B with its defaults", etr_safe_how_name(g_how), g_count,
            g_path[0] ? g_path : "- (no DM_SAFE_DIR: failures are not counted)", g_marker.why[0] ? ", last: " : "", g_marker.why, sm && *sm ? sm : "-");
    // 3. the test
    int s = 0; const int k = etr_safe_fake_parse(getenv("DM_GFX_FAKE_GPU_CRASH"), &s);
    if (k) {
        atomic_store(&g_fake_at_ns, mono_ns() + (uint64_t)s * 1000000000ull); atomic_store(&g_fake_kind, k);
        LOG(RED "[safe] test DM_GFX_FAKE_GPU_CRASH=%s: %s at the first route B submit %d s after this boot", getenv("DM_GFX_FAKE_GPU_CRASH"),
            k == ETR_FAKE_REC ? "SIGBUS on the submitting thread" : k == ETR_FAKE_LOST ? "the submit fails with VK_ERROR_DEVICE_LOST" : "a fence counted as never signalled", s);
    }
}
int etr_safe_step_now(void);
int etr_safe_step_now(void) { return g_step; }

// ---- counting
static size_t cat(char *o, size_t at, size_t cap, const char *s) { while (s && *s && at + 1 < cap) o[at++] = *s++; o[at] = 0; return at; }
static size_t dec(char *o, size_t at, size_t cap, long long v) {
    char t[24]; int n = 0; unsigned long long u = v < 0 ? 0ull - (unsigned long long)v : (unsigned long long)v;
    do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u && n < 23);
    if (v < 0 && at + 1 < cap) o[at++] = '-';
    while (n && at + 1 < cap) o[at++] = t[--n];
    o[at] = 0; return at;
}
static const char *family_name(void) {
    const etr_vkn_pol *p = etr_vkn_pol_info ? etr_vkn_pol_info() : NULL;
    return p && p->resolved ? vkn_policy_class_name(p->cls) : "?";
}
// The count in gfx-safe-mode + 1, once per process; signal-safe. Returns the new count (0 = not recorded: no files dir, or recorded already).
// The name dm/gfx/vkn's frame code calls (vkn_mtf.c safe_count; weak there).
int xbg_safe_mode_record(const char *why);
int xbg_safe_mode_record(const char *why) {
    if (!g_path[0] || atomic_exchange(&g_recorded, 1)) return 0;
    const int fd = open(g_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600); if (fd < 0) return 0;
    char b[1024]; const ssize_t r = read(fd, b, sizeof b - 1); int c = 0;
    if (r > 0) { b[r] = 0; for (const char *p = b; *p;) { if (!strncmp(p, "count=", 6)) { for (const char *q = p + 6; *q >= '0' && *q <= '9'; q++) c = c * 10 + (*q - '0'); break; } while (*p && *p != '\n') p++; if (*p) p++; } }
    c = c < 99 ? c + 1 : 99;
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); const long long ms = (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    char o[512]; size_t n = 0;
    n = cat(o, n, sizeof o, "count="); n = dec(o, n, sizeof o, c); n = cat(o, n, sizeof o, "\nstep="); n = dec(o, n, sizeof o, g_step);
    n = cat(o, n, sizeof o, "\npid="); n = dec(o, n, sizeof o, getpid()); n = cat(o, n, sizeof o, "\ntime="); n = dec(o, n, sizeof o, ms);
    n = cat(o, n, sizeof o, "\nfamily="); n = cat(o, n, sizeof o, family_name()); n = cat(o, n, sizeof o, "\nnative=1\nwhy=");
    for (const char *w = why ? why : "?"; *w && n + 2 < sizeof o; w++) o[n++] = *w == '\n' || *w == '\t' ? ' ' : *w;
    o[n++] = '\n'; o[n] = 0;
    if (lseek(fd, 0, SEEK_SET) == 0 && ftruncate(fd, 0) == 0 && write(fd, o, n) == (ssize_t)n) {}
    fsync(fd); close(fd);
    const int next = c < ETR_SAFE_MAX_STEP ? c : ETR_SAFE_MAX_STEP;
    char line[400]; size_t m = 0;
    m = cat(line, m, sizeof line, "[dm] " RED "[safe] graphics failure ("); m = cat(line, m, sizeof line, why ? why : "?");
    m = cat(line, m, sizeof line, "): gfx-safe-mode count -> "); m = dec(line, m, sizeof line, c); m = cat(line, m, sizeof line, " (this run had step ");
    m = dec(line, m, sizeof line, g_step); m = cat(line, m, sizeof line, "; the next start, counted, turns on step "); m = dec(line, m, sizeof line, next > g_step ? next : g_step);
    m = cat(line, m, sizeof line, ")\n");
    if (write(2, line, m) < 0) {}
    return c;
}
// host/crash.c (weak), in the signal handler after the dump: is this crash a graphics failure? Then counted.
void dm_safe_crash_classify(int sig, uint64_t addr, uint64_t pc, uint64_t lr);
void dm_safe_crash_classify(int sig, uint64_t addr, uint64_t pc, uint64_t lr) {
    (void)addr;
    if (sig == SIGALRM) return;   // the test watchdog (DM_WATCH), whatever thread it lands on: never a graphics failure
    char thread[32] = "?"; prctl(PR_GET_NAME, (unsigned long)thread, 0, 0, 0); thread[31] = 0;
    Dl_info pi = {0}, li = {0};
    const char *pcl = pc && dladdr((void *)(uintptr_t)pc, &pi) ? pi.dli_fname : NULL, *lrl = lr && dladdr((void *)(uintptr_t)lr, &li) ? li.dli_fname : NULL;
    char why[200]; size_t n = 0; why[0] = 0;
    if (sig == SIGBUS && atomic_load(&g_fake_fired)) { n = cat(why, n, sizeof why, "test DM_GFX_FAKE_GPU_CRASH=rec on thread "); n = cat(why, n, sizeof why, thread); }
    else if (etr_safe_gfx_lib(pcl) || etr_safe_gfx_lib(lrl)) {
        const char *lib = etr_safe_gfx_lib(pcl) ? pcl : lrl, *b = strrchr(lib, '/');
        n = cat(why, n, sizeof why, "crash in the GPU driver "); n = cat(why, n, sizeof why, b ? b + 1 : lib); n = cat(why, n, sizeof why, " on thread "); n = cat(why, n, sizeof why, thread);
    } else if (etr_safe_gfx_thread(thread)) { n = cat(why, n, sizeof why, "crash on the graphics thread "); n = cat(why, n, sizeof why, thread); }
    if (!why[0]) {
        char line[256]; size_t m = 0;
        m = cat(line, m, sizeof line, "[dm] [safe] crash (signal "); m = dec(line, m, sizeof line, sig); m = cat(line, m, sizeof line, ", thread "); m = cat(line, m, sizeof line, thread);
        m = cat(line, m, sizeof line, ") not counted as a graphics failure: not a GPU driver / graphics thread, pc / lr not in a GPU driver\n");
        if (write(2, line, m) < 0) {}
        return;
    }
    n = cat(why, n, sizeof why, ", signal "); n = dec(why, n, sizeof why, sig);
    xbg_safe_mode_record(why);
}
// dm/gfx/vkn/vkn_mtf.c (weak), right before each route B vkQueueSubmit: the test, once its time has come. 0 = submit as usual; 1 = this
// submit fails with VK_ERROR_DEVICE_LOST (the caller takes its real failure path: counted, latched); 2 = count a fence that never signalled.
// rec raises SIGBUS here (the crash handler counts it).
int vkn_safe_fake_submit(void);
int vkn_safe_fake_submit(void) {
    if (__builtin_expect(!atomic_load_explicit(&g_fake_kind, memory_order_relaxed), 1)) return 0;
    uint64_t at = atomic_load(&g_fake_at_ns);
    if (!at || mono_ns() < at || !atomic_compare_exchange_strong(&g_fake_at_ns, &at, 0)) return 0;
    const int k = atomic_load(&g_fake_kind);
    if (k == ETR_FAKE_REC) {
        char t[32] = "?"; prctl(PR_GET_NAME, (unsigned long)t, 0, 0, 0); t[31] = 0;
        LOG(RED "[safe] test DM_GFX_FAKE_GPU_CRASH=rec: SIGBUS on thread %s", t);
        atomic_store(&g_fake_fired, 1); raise(SIGBUS); return 0;
    }
    LOG(RED "[safe] test DM_GFX_FAKE_GPU_CRASH=%s: this submit %s", k == ETR_FAKE_LOST ? "lost" : "hang", k == ETR_FAKE_LOST ? "fails with VK_ERROR_DEVICE_LOST" : "counts as a fence that never signalled");
    return k == ETR_FAKE_LOST ? 1 : 2;
}
// After a counted device loss (vkn_mtf.c, weak): one note for the app (SafeMode.java shows "lost" as a message) - the game cannot draw again.
void vkn_safe_note_lost(const char *what);
void vkn_safe_note_lost(const char *what) {
    char d[200]; snprintf(d, sizeof d, "%s; the next start uses step %d", what ? what : "?", g_count + 1 < ETR_SAFE_MAX_STEP ? g_count + 1 : ETR_SAFE_MAX_STEP);
    event("lost", d);
}
// For the app (JNI nativeSafeModeStatus): "<eligible>\t<step>\t<how>\t<family>\t<count>\t<last why>\t<switches set>" ("" before the boot).
const char *xbg_safe_mode_status(void);
const char *xbg_safe_mode_status(void) {
    if (!g_booted) return "";
    snprintf(g_status, sizeof g_status, "1\t%d\t%s\t%s\t%d\t%s\t%s", g_step, etr_safe_how_name(g_how), family_name(), g_count, g_marker.why, g_set);
    return g_status;
}
// The next in-process note for the app ("<kind>\t<detail>"), copied into out; 0 = none.
int xbg_safe_mode_event(char *out, size_t n);
int xbg_safe_mode_event(char *out, size_t n) {
    pthread_mutex_lock(&g_ev_mu);
    int r = 0;
    if (g_ev_n && n) { snprintf(out, n, "%s", g_ev[0]); memmove(g_ev[0], g_ev[1], sizeof g_ev[0] * 3); g_ev_n--; r = 1; }
    pthread_mutex_unlock(&g_ev_mu);
    return r;
}
// Host tests: forget the boot (the next etr_safe_boot decides again).
void etr_safe_test_reset(void);
void etr_safe_test_reset(void) { g_booted = 0; g_step = 0; g_count = 0; g_how = ETR_SAFE_OFF; g_path[0] = g_set[0] = 0; atomic_store(&g_recorded, 0); atomic_store(&g_fake_kind, 0); atomic_store(&g_fake_at_ns, 0); atomic_store(&g_fake_fired, 0); g_ev_n = 0; }
#endif
