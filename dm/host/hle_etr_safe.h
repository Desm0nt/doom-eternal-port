// [ETERNAL 7.4 3.12] The GPU safe-mode ladder of route B (docs/NATIVE_ROADMAP_2026-11-27.md 7.4; owner 3.12: "ideally replace the whole NVN
// with native" - the translator is no longer the last rung). Pure functions over strings (no allocation, no device, no I/O) so the host test
// (dm/host/tests/etr_safe_test.c) calls the production rules. The run-time side is hle_etr_safe.c.
//
// A run that ends in a graphics failure (VK_ERROR_DEVICE_LOST or a submit not finished after 5 s in route B's frame, dm/gfx/vkn/vkn_mtf.c;
// a native crash in the GPU driver's code or on a driver / graphics thread, host/crash.c) adds one to <files>/gfx-safe-mode (DOOM 2016 /
// DOS2 format: frontend-common SafeMode.java and DmGuard read it). The next start turns on step min(count, 3), before every reader of a
// switch (host_thread / host_preload, before etr_vkn_boot and the Vulkan device). Every step stays on route B (DM_VK_NATIVE=1) on every GPU
// family; a switch dm/env sets is kept (the test runs' own values), anything else is replaced.
//   step 1  route B's stage-5 techniques off - the frame drawn as fast53 drew it (before stage 5): the two-phase pre-pass and its HiZ
//           (PRE2), our clusters (CLUSTER), our TAA / last pass (TAALITE), depth / stencil by aspect (FXPASS), light + fog in one pass
//           (LIGHT1), STORE_OP_NONE (ONCHIP), light vertex modules (VSLITE), visible-only series of the counter (RUNS_CNT), compute mip
//           chains (POST), and the ones already off by default (SHCACHE, MEDIUMP, VISBUF, MERGE) pinned off;
//   step 2  + the recording and memory techniques of stages 3-5: draws recorded in data / BDA (REC1) and their series (RUNS), parallel
//           recording (PARREC), the compute cull (CULL), the exact compute patches (SH), GPU BC transcode (BCGPU) and GPU de-swizzle
//           (TEXFILL_GPU), the pipeline warm-up and its cache file (WARM), one module / pipeline build at a time (DM_GFX_PIPE_SERIAL=1);
//   step 3  + the conservative basics of route B (was: the translator, DM_VK_NATIVE=0): no surface queries / conditional rendering (VIS=0,
//           "б": draw what Umbra gave), pools mapped anywhere (POOL_PLACE=0), one submit per buffer (SUBMIT=0), NVN calls through the
//           thunks (DIRECT=0; not in a build without the HLE NVN, 7.3б), every draw call locked (DRAWFAST=0), no draw sort (SORT=0), no render-target sharing (ALIAS=0), physical
//           pools on the HLE's memfd instead of our exported dma-buf (NONVN=0x1e).
// Each "=0" is the documented old behaviour of its switch (owner rule: new on by default, old = 0), not a new path.
// DM_SAFE_MODE: unset / auto = the counted step; 0 / off = none; on = at least step 1; 1..3 = that step.
#ifndef DM_HLE_ETR_SAFE_H
#define DM_HLE_ETR_SAFE_H
#include <stdlib.h>
#include <string.h>

enum { ETR_SAFE_MAX_STEP = 3 };
enum { ETR_SAFE_COUNTED = 0, ETR_SAFE_FORCED = 1, ETR_SAFE_ON = 2, ETR_SAFE_OFF = 3 };
static inline const char *etr_safe_how_name(int how) {
    switch (how) { case ETR_SAFE_COUNTED: return "counted"; case ETR_SAFE_FORCED: return "forced"; case ETR_SAFE_ON: return "on"; default: return "off"; }
}
// This start's step from DM_SAFE_MODE and the counted failures (DOOM 2016 / DOS2 rule, without the PowerVR alias and the old-path gate).
static inline int etr_safe_step(const char *safe_mode, int count, int *how) {
    int h = ETR_SAFE_COUNTED, step = count < 0 ? 0 : count > ETR_SAFE_MAX_STEP ? ETR_SAFE_MAX_STEP : count;
    if (safe_mode && *safe_mode && strcmp(safe_mode, "auto")) {
        if (!strcmp(safe_mode, "off") || !strcmp(safe_mode, "0")) { h = ETR_SAFE_OFF; step = 0; }
        else if (!strcmp(safe_mode, "on")) { h = ETR_SAFE_ON; if (step < 1) step = 1; }
        else if (*safe_mode >= '1' && *safe_mode <= '9') { h = ETR_SAFE_FORCED; step = atoi(safe_mode); if (step > ETR_SAFE_MAX_STEP) step = ETR_SAFE_MAX_STEP; }
        // anything else: counted (an unknown word does not turn safe mode off)
    }
    if (how) *how = h;
    return step;
}

typedef struct { const char *key, *value; unsigned char step; } etr_safe_switch;
static const etr_safe_switch k_etr_safe_rows[] = {
    // step 1: the stage-5 techniques (fast53's frame)
    {"DM_VK_NATIVE_PRE2", "0", 1}, {"DM_VK_NATIVE_CLUSTER", "0", 1}, {"DM_VK_NATIVE_TAALITE", "0", 1}, {"DM_VK_NATIVE_FXPASS", "0", 1},
    {"DM_VK_NATIVE_LIGHT1", "0", 1}, {"DM_VK_NATIVE_ONCHIP", "0", 1}, {"DM_VK_NATIVE_VSLITE", "0", 1}, {"DM_VK_NATIVE_RUNS_CNT", "0", 1},
    {"DM_VK_NATIVE_POST", "0", 1}, {"DM_VK_NATIVE_SHCACHE", "0", 1}, {"DM_VK_NATIVE_MEDIUMP", "0", 1}, {"DM_VK_NATIVE_VISBUF", "0", 1},
    {"DM_VK_NATIVE_MERGE", "0", 1},
    // step 2: recording and memory techniques (stages 3-5), one build at a time
    {"DM_VK_NATIVE_REC1", "0", 2}, {"DM_VK_NATIVE_RUNS", "0", 2}, {"DM_VK_NATIVE_PARREC", "0", 2}, {"DM_VK_NATIVE_CULL", "0", 2},
    {"DM_VK_NATIVE_SH", "0", 2}, {"DM_VK_NATIVE_BCGPU", "0", 2}, {"DM_VK_NATIVE_TEXFILL_GPU", "0", 2}, {"DM_VK_NATIVE_WARM", "0", 2},
    {"DM_GFX_PIPE_SERIAL", "1", 2},
    // step 3: route B's conservative basics (the rung the translator was)
    {"DM_VK_NATIVE_VIS", "0", 3}, {"DM_VK_NATIVE_POOL_PLACE", "0", 3}, {"DM_VK_NATIVE_SUBMIT", "0", 3},
#ifndef DM_NO_HLE_NVN   // [7.3б] the thunks and the big-stack wrapper are the HLE NVN's: a build without it keeps DIRECT=1 (hle_etr_vkn_direct.c)
    {"DM_VK_NATIVE_DIRECT", "0", 3},
#endif
    {"DM_VK_NATIVE_DRAWFAST", "0", 3}, {"DM_VK_NATIVE_SORT", "0", 3}, {"DM_VK_NATIVE_ALIAS", "0", 3}, {"DM_VK_NATIVE_NONVN", "0x1e", 3},
};
enum { ETR_SAFE_ROWS = sizeof k_etr_safe_rows / sizeof k_etr_safe_rows[0] };
// The switches of a step, in order (every row of steps 1..step). Returns how many were written (at most max).
static inline int etr_safe_switches(int step, etr_safe_switch *out, int max) {
    int n = 0;
    for (int i = 0; i < ETR_SAFE_ROWS && step > 0; i++) if (k_etr_safe_rows[i].step <= step && n < max) out[n++] = k_etr_safe_rows[i];
    return n;
}
static inline const char *etr_safe_step_text(int step) {
    switch (step) {
    case 0: return "nothing changed";
    case 1: return "route B's stage-5 techniques off (two-phase pre-pass + HiZ, own clusters, own TAA, depth by aspect, light + fog in one pass, STORE_OP_NONE, light vertex modules, visible-only series, compute mip chains): the frame as fast53 drew it";
    case 2: return "step 1 + draws recorded in data, their series, parallel recording, the compute cull, the compute patches, GPU BC / de-swizzle, the pipeline warm-up off; one pipeline build at a time";
#ifdef DM_NO_HLE_NVN
    default: return "step 2 + route B's conservative basics: no surface queries / conditional rendering, pools mapped anywhere, one submit per buffer, no draw sort, no render-target sharing, physical pools on a memfd";
#else
    default: return "step 2 + route B's conservative basics: no surface queries / conditional rendering, pools mapped anywhere, one submit per buffer, NVN calls through the thunks, no draw sort, no render-target sharing, physical pools on the HLE's memory";
#endif
    }
}

// The marker file <files>/gfx-safe-mode: "key=value" lines (count, step, pid, time = wall clock ms, family, native, why); unknown keys skipped,
// no "count=" = 0. The DOOM 2016 / DOS2 format (frontend-common SafeMode.Marker, DmGuard).
typedef struct { int count, step, pid, native; long long time_ms; char family[16], why[200]; } etr_safe_marker;
static inline void etr_safe_parse(const char *text, etr_safe_marker *m) {
    memset(m, 0, sizeof *m); m->step = -1; m->native = -1;
    if (!text) return;
    for (const char *p = text; *p;) {
        const char *e = p; while (*e && *e != '\n') e++;
        const size_t len = (size_t)(e - p);
#define ETR_SAFE_KEY(k) (len > sizeof(k) - 1 && !strncmp(p, k, sizeof(k) - 1) && p[sizeof(k) - 1] == '=' ? p + sizeof(k) : NULL)
        const char *v;
        if ((v = ETR_SAFE_KEY("count"))) m->count = atoi(v);
        else if ((v = ETR_SAFE_KEY("step"))) m->step = atoi(v);
        else if ((v = ETR_SAFE_KEY("pid"))) m->pid = atoi(v);
        else if ((v = ETR_SAFE_KEY("native"))) m->native = atoi(v) ? 1 : 0;
        else if ((v = ETR_SAFE_KEY("time"))) m->time_ms = atoll(v);
        else if ((v = ETR_SAFE_KEY("family")) || (v = ETR_SAFE_KEY("why"))) {
            char *dst = p[0] == 'f' ? m->family : m->why; const size_t cap = p[0] == 'f' ? sizeof m->family : sizeof m->why;
            size_t n = (size_t)(e - v); if (n && v[n - 1] == '\r') n--; if (n >= cap) n = cap - 1;
            memcpy(dst, v, n); dst[n] = 0;
        }
#undef ETR_SAFE_KEY
        p = *e ? e + 1 : e;
    }
    if (m->count < 0) m->count = 0;
}
// Who decides a switch of the step: the player's own value (dm/env, the launch environment) is kept, anything else (the app's defaults,
// none) is replaced. player: 1 = dm/env / launch env set it, 0 = not, -1 = unknown (no JNI tracking: a host build) -> any set value is kept.
static inline int etr_safe_should_set(const char *have, int player) { return player > 0 ? 0 : player < 0 ? !have : 1; }

// Crash classification (signal handler; table reads and string compares only): a GPU driver thread or one of ours that drives the GPU, the
// code of a GPU driver library.
static inline int etr_safe_gfx_thread(const char *t) {
    if (!t || !*t) return 0;
    static const char *const k[] = {"dm-present", "dm-acquire", "dm-gfx", "vkn-", "nvn-translate", "mali-", "pvr", "IMG", "Vk", "vk", "tu_", "pan", "Mali", "gsl", "kgsl"};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) if (!strncmp(t, k[i], strlen(k[i]))) return 1;
    return 0;
}
static inline int etr_safe_gfx_lib(const char *path) {
    if (!path || !*path) return 0;
    const char *b = strrchr(path, '/'); b = b ? b + 1 : path;
    static const char *const k[] = {"vulkan", "mali", "GLES_", "pvr", "IMG", "srv_um", "freedreno", "panfrost", "panvk", "adreno", "libgsl", "llvm-glnext", "libVkLayer"};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) if (strstr(b, k[i])) return 1;
    return 0;
}
// DM_GFX_FAKE_GPU_CRASH=<s>[:rec|lost|hang] (test): rec = SIGBUS on the thread of the first route B submit after s seconds, lost = that submit
// fails with VK_ERROR_DEVICE_LOST (route B's real path: counted, latched), hang = it is counted as a fence that never signalled. 0 = none.
enum { ETR_FAKE_NONE = 0, ETR_FAKE_REC = 1, ETR_FAKE_LOST = 2, ETR_FAKE_HANG = 3 };
static inline int etr_safe_fake_parse(const char *e, int *seconds) {
    *seconds = 0; if (!e || !*e) return ETR_FAKE_NONE;
    const int s = atoi(e); if (s <= 0) return ETR_FAKE_NONE;
    *seconds = s; const char *k = strchr(e, ':');
    if (!k || !strcmp(k + 1, "rec")) return ETR_FAKE_REC;
    if (!strcmp(k + 1, "lost")) return ETR_FAKE_LOST;
    if (!strcmp(k + 1, "hang")) return ETR_FAKE_HANG;
    return ETR_FAKE_REC;
}
#endif
