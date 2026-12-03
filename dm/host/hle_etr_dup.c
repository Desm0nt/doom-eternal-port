// [ETERNAL route B, dup 3.12] The dead index counter of the triangle-cull records (DM_ETR_DUP_TCREC) and the live A/B switch
// (DM_ETR_DUP_AB). Interface and the reasons: hle_etr_dup.h. main = main.raw of update v983040 (Ghidra / capstone: work/dup-re).
//
// The block (two copies in 0x331f420, the front end's per-entity function; x28 = the view's front-end context, x24 = the surface entry,
// w9 = the surface's index count, [x29-0x14] = a spill of it):
//   0x331f71c ldr x10, [x28, #0x258]        the index counter
//   ..f730    ldaxr w12, [x10] / add w14, w12, w13 / stlxr w15, w14, [x10] / cbnz w15, ..f730     <- window "counter" (4 words)
//   ..f740    ldur w10, [x29, #-0x14]; add w10, w10, w12 (old + count); ... cmp w10, limit ([[x28+0x18]+0x3c] = 0x900000); b.ge no slot
//   ..f75c    sub w10, w10, w9 = firstIndex;  the slot: ldaxr/stlxr on [x28+0x260] by the record count (live, untouched)
//   ..f7a0    smaddl x14, w9, w18, x13 / cmp w12, #1 / str d9, [x14] / str w10, [x14, #8]                <- window "records" (4 words)
//   ..f7b0    b.hi the multi-record loop (records only) ; ..f7b4 the slot word (live)
// Copy 2: counter window 0x3321844, records window 0x33218c8 (smaddl x14, w9, w14, x13 / ... / str d1, [x14] / ...), b.hi at 0x33218d8.
// Registers the trampolines touch: x16 (dead at all four windows: its next use is a def - stlxr w16 / ubfx w16), x15 (dead after the
// counter's loop: next def add w15), w12 (= 0 on the skip path: firstIndex = 0, the limit test sees the count alone), flags (the next
// instruction after each return does not read them, except b.hi after the records window, which gets the original cmp).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#if defined(__aarch64__) && !defined(DM_HOST_TEST)
#include <sys/mman.h>
#endif
#include "hle_etr_dup.h"
#include "dm_cpu.h"   // [relmods 3.12] port-common lse-select (APP-04)

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

const uint64_t etr_dup_tc_site[ETR_DUP_TC_N] = {0x331f730, 0x331f7a0, 0x3321844, 0x33218c8};
const uint32_t etr_dup_tc_orig[ETR_DUP_TC_N][4] = {
    {0x885ffd4c, 0x0b0d018e, 0x880ffd4e, 0x35ffffaf},   // ldaxr w12, [x10]; add w14, w12, w13; stlxr w15, w14, [x10]; cbnz w15, -12
    {0x9b32352e, 0x7100059f, 0xfd0001c9, 0xb90009ca},   // smaddl x14, w9, w18, x13; cmp w12, #1; str d9, [x14]; str w10, [x14, #8]
    {0x885ffd4c, 0x0b0d018e, 0x880ffd4e, 0x35ffffaf},   // copy 2: the same counter loop
    {0x9b2e352e, 0x7100059f, 0xfd0001c1, 0xb90009ca},   // smaddl x14, w9, w14, x13; cmp w12, #1; str d1, [x14]; str w10, [x14, #8]
};

// ---------------------------------------------------------------- the words (aarch64; built on any host for the tests)
enum { LDRB16 = 0x39400210, BR16 = 0xd61f0200, NOP = 0xd503201f, MOVW12Z = 0x2a1f03ec, LDRX15CTX = 0xf9400f8f, LDRW15LIM = 0xb9403def,
       CMPW14W15 = 0x6b0f01df, MOVX15ONE = 0xd280002f, STADDX15 = 0xf82f021f, CMPW16_3 = 0x71000e1f,
       LDRX15X16 = 0xf940020f, ADDX15ONE = 0x910005ef, STRX15X16 = 0xf900020f };   // [relmods] the ARMv8.0 count: ldr / add / str x15 at [x16]
static uint32_t ldrlit16(int from, int to) { return 0x58000000u | ((uint32_t)(to - from) & 0x7ffff) << 5 | 16u; }
static uint32_t bcond(int from, int to, unsigned c) { return 0x54000000u | ((uint32_t)(to - from) & 0x7ffff) << 5 | c; }
static uint32_t cbzw16(int from, int to) { return 0x34000000u | ((uint32_t)(to - from) & 0x7ffff) << 5 | 16u; }
static uint32_t tbnz16b0(int from, int to) { return 0x37000000u | ((uint32_t)(to - from) & 0x3fff) << 5 | 16u; }
static uint32_t bto(int from, int to) { return 0x14000000u | ((uint32_t)(to - from) & 0x3ffffff); }
static void lit(uint32_t *p, uint64_t v) { p[0] = (uint32_t)v; p[1] = (uint32_t)(v >> 32); }
enum { C_EQ = 0, C_LT = 0xb };

void etr_dup_tc_entry(uint32_t w[4], uint64_t tramp) { w[0] = 0x58000050u; w[1] = BR16; lit(w + 2, tramp); }

int etr_dup_tc_build(uint32_t *t, uint64_t at, uint64_t base, uint64_t flag, uint64_t cnt, uint32_t off[ETR_DUP_TC_N], int lse) {
    (void)at;
    memset(t, 0, ETR_DUP_TC_WORDS * 4);
    for (int i = 0; i < ETR_DUP_TC_N; i++) {
        uint32_t *p = t + 32 * i; off[i] = (uint32_t)(32 * i);
        const uint32_t *o = etr_dup_tc_orig[i]; const uint64_t site = etr_dup_tc_site[i];
        for (int k = 0; k < 32; k++) p[k] = NOP;
        if (!(i & 1)) {   // the counter: flag bit 0 (1 / 3) skips the atomic; 2 = the original + the limit count
            enum { SKIP = 17, RET = 15, LF = 20, LC = 22, LR = 24 };
            p[0] = ldrlit16(0, LF); p[1] = LDRB16; p[2] = tbnz16b0(2, SKIP);
            p[3] = o[0]; p[4] = o[1]; p[5] = o[2]; p[6] = o[3];   // the loop as it was (cbnz back 3 words: position independent)
            p[7] = cbzw16(7, RET);                                // flag 0: done
            p[8] = LDRX15CTX; p[9] = LDRW15LIM; p[10] = CMPW14W15; p[11] = bcond(11, RET, C_LT);   // old + count < limit: a slot
            p[12] = ldrlit16(12, LC); p[13] = MOVX15ONE; p[14] = STADDX15;                       // the original refused a slot here
            if (!lse) {   // [relmods 3.12, APP-04] no LSE (stadd = SIGILL): ldr x15, [x16], then out of line (words 26..28: the free tail) add / str, back
                enum { V80 = 26 };
                p[13] = LDRX15X16; p[14] = bto(14, V80); p[V80] = ADDX15ONE; p[V80 + 1] = STRX15X16; p[V80 + 2] = bto(V80 + 2, RET);
            }
            p[RET] = ldrlit16(RET, LR); p[16] = BR16;
            p[SKIP] = MOVW12Z; p[18] = bto(18, RET);
            lit(p + LF, flag); lit(p + LC, cnt); lit(p + LR, base + site + 16);
        } else {          // the records: flag 3 skips the two stores and the multi-record loop
            enum { SKIP = 10, LF = 12, LR = 14, LS = 16 };
            p[0] = o[0]; p[1] = ldrlit16(1, LF); p[2] = LDRB16; p[3] = CMPW16_3; p[4] = bcond(4, SKIP, C_EQ);
            p[5] = o[2]; p[6] = o[3]; p[7] = o[1];                // the stores, then the cmp the b.hi reads
            p[8] = ldrlit16(8, LR); p[9] = BR16;
            p[SKIP] = ldrlit16(SKIP, LS); p[11] = BR16;
            lit(p + LF, flag); lit(p + LR, base + site + 16); lit(p + LS, base + site + 20);
        }
    }
    return ETR_DUP_TC_WORDS;
}

int etr_dup_tc_mode(const char *env, int dead, const char **why) {
    const char *dummy; if (!why) why = &dummy;
    if (env && *env) {
        const int m = (int)strtol(env, NULL, 0);
        if (m < 0 || m > 3) { *why = "DM_ETR_DUP_TCREC not 0..3: off"; return 0; }
        if (!m) { *why = "DM_ETR_DUP_TCREC=0: the engine's code"; return 0; }
        if (!dead && m != 2) { *why = "the records are live (no GSDEAD decision: fwd_direct / TRICULL 1 / no compute cull): only =2 runs"; return 0; }
        *why = m == 1 ? "set: the counter skipped" : m == 2 ? "set: verify (the engine's code + the limit count)" : "set: the counter and the record stores skipped (experiment)";
        return m;
    }
    if (!dead) { *why = "the records are live (no GSDEAD decision): off"; return 0; }
    *why = "default: the records are dead (GSDEAD), the counter skipped";
    return 1;
}

// ---------------------------------------------------------------- live state
static _Atomic uint8_t g_tcflag;        // read by the trampolines
static _Atomic uint64_t g_limit_hits; // =2: surfaces the original refused a slot
static int g_mode, g_on;
static int g_ab_s;                    // DM_ETR_DUP_AB seconds (0 = off)
static _Atomic int g_ab_state = -1;   // 0 new, 1 old
uint64_t etr_dup_tc_limit_hits(void) { return atomic_load_explicit(&g_limit_hits, RLX); }
int etr_dup_ab_state(void) { return atomic_load_explicit(&g_ab_state, RLX); }
void etr_dup_test_set(int mode) { g_mode = mode; g_on = 1; atomic_store(&g_tcflag, (uint8_t)mode); }
uint8_t etr_dup_test_flag(void) { return atomic_load(&g_tcflag); }

int etr_vkn_gsdead_applied(void) __attribute__((weak));                 // hle_etr_vkn_gsdead.c: the 2.5 decision (records dead)
uint64_t etr_vkn_frame_cpu_t0(uint64_t *ep) __attribute__((weak));      // hle_etr_vkn_frame.c: MAIN's begin, the frame number
uint64_t etr_vkn_frame_cpu_last(double *ms) __attribute__((weak));      // the counter's C of the last finished frame
uint64_t etr_vkn_draw_stat(const char *n) __attribute__((weak));        // hle_etr_vkn_draw.c: "draws" since the start

static uint64_t mono_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }

// ---- the census: everything is accounted by the state in effect at each 2 ms tick (key = TCREC flag on | Umbra adaptive << 1), so any
// toggling works: our A/B (DM_ETR_DUP_AB=<s> flips the flag) and a console A/B (DM_GAME_CMD_EVERY="r_umbraAdaptiveOcclusionThreshold
// 0;r_umbraAccurateOcclusionThreshold 100|r_umbraAdaptiveOcclusionThreshold 1"). Umbra's adaptive accuracy (0x32294e0): when the SUM of
// its jobs' times last frame > r_umbraAdaptiveOcclusionThresholdMsec (12), r_umbraAccurateOcclusionThreshold *= Step (0.9) down to Min
// (10), else /= Step up to Max (100): busy workers -> a shorter accurate-occlusion distance -> more draws. The cvars: pointer globals
// main+0x765a088 (threshold, float +0xc), +0x765a2e0 (adaptive, int +8), +0x765a178 (min), +0x765a100 (max), +0x765a268 (msec).
enum { UM_THR = 0x765a088, UM_ADAPT = 0x765a2e0, UM_MIN = 0x765a178, UM_MAX = 0x765a100, UM_MSEC = 0x765a268 };
static uint8_t *g_base; static uint64_t g_size;
static const uint8_t *cvar_obj(uint64_t glob) {   // the cvar object a pointer global names (the engine's internal cvar: heap), NULL until readable
    static uint64_t ok_p[8], ok_g[8];
    if (!g_base || glob + 8 > g_size) return NULL;
    const uint64_t p = *(const volatile uint64_t *)(g_base + glob);
    if (!p || (p & 3) || p >> 48) return NULL;
    for (int i = 0; i < 8; i++) if (ok_g[i] == glob && ok_p[i] == p) return (const uint8_t *)(uintptr_t)p;
#if defined(__linux__) || defined(__ANDROID__)
    uint8_t v[16]; struct iovec lo = {v, 16}, rm = {(void *)(uintptr_t)p, 16};   // readable? (fails with EFAULT, no fault)
    if (syscall(SYS_process_vm_readv, (long)getpid(), &lo, 1L, &rm, 1L, 0L) != 16) return NULL;
#endif
    for (int i = 0; i < 8; i++) if (!ok_g[i] || ok_g[i] == glob) { ok_g[i] = glob; ok_p[i] = p; break; }
    return (const uint8_t *)(uintptr_t)p;
}
void etr_dup_test_image(uint8_t *base, uint64_t size) { g_base = base; g_size = size; }
int etr_dup_umbra(float *thr, int *adaptive) {   // 0 = not readable (yet)
    const uint8_t *t = cvar_obj(UM_THR), *a = cvar_obj(UM_ADAPT);
    if (!t || !a) return 0;
    *thr = *(const volatile float *)(t + 0xc); *adaptive = *(const volatile int *)(a + 8) != 0;
    return 1;
}
void etr_dup_acc_tick(etr_dup_acc *A, int key, double dt_s, uint64_t dframes, uint64_t ddraws, double c_ms, int um_ok, float thr) {
    etr_dup_acc *x = &A[key & 3];
    x->secs += dt_s; x->frames += dframes; x->draws += ddraws;
    if (c_ms >= 0) { x->csum += c_ms; x->cn++; }
    if (um_ok) { x->tsum += thr; x->tn++; if (!x->tn_mm || thr < x->tmin) x->tmin = thr; if (!x->tn_mm || thr > x->tmax) x->tmax = thr; x->tn_mm = 1; }
}
int etr_dup_acc_line(const etr_dup_acc *A, char *out, size_t cap) {
    int o = 0; out[0] = 0;
    for (int k = 0; k < 4 && o >= 0 && (size_t)o < cap; k++) {
        const etr_dup_acc *x = &A[k];
        if (x->secs <= 0) continue;
        o += snprintf(out + o, cap - (size_t)o, "%s TCREC %s, Umbra adaptive %s: %.1f s, frames %llu (%.1f/s), C %.2f ms, draws %.0f a frame, "
                      "Umbra accurate-occlusion threshold %.1f (min %.1f, max %.1f)", o ? ";" : "", k & 1 ? "on" : "off", k & 2 ? "on" : "off", x->secs,
                      (unsigned long long)x->frames, (double)x->frames / x->secs, x->cn ? x->csum / (double)x->cn : -1.0,
                      x->frames ? (double)x->draws / (double)x->frames : 0.0, x->tn ? x->tsum / (double)x->tn : -1.0, (double)x->tmin, (double)x->tmax);
    }
    return o;
}
static void *census_thread(void *arg) {
    (void)arg;
    static etr_dup_acc A[4]; static char line[2048];
    uint64_t t_prev = mono_now(), t_line = t_prev, t_flip = t_prev, last_n = 0, ep_prev = 0, dr_prev = 0, h_last = 0; int st = 0;
    if (etr_vkn_frame_cpu_t0) etr_vkn_frame_cpu_t0(&ep_prev);
    if (etr_vkn_draw_stat) dr_prev = etr_vkn_draw_stat("draws");
    if (g_ab_s) { atomic_store_explicit(&g_ab_state, 0, RLX); atomic_store_explicit(&g_tcflag, (uint8_t)g_mode, RLX); }
    for (;;) {
        struct timespec ts = {0, 2000000}; nanosleep(&ts, NULL);   // 2 ms: every frame's C is seen (frames >= 8 ms)
        const uint64_t t = mono_now();
        double c = -1; if (etr_vkn_frame_cpu_last) { double ms = 0; const uint64_t n = etr_vkn_frame_cpu_last(&ms); if (n != last_n) { if (last_n && ms >= 0) c = ms; last_n = n; } }
        uint64_t ep = ep_prev, dr = dr_prev; if (etr_vkn_frame_cpu_t0) etr_vkn_frame_cpu_t0(&ep); if (etr_vkn_draw_stat) dr = etr_vkn_draw_stat("draws");
        float thr = 0; int ad = 0; const int um = etr_dup_umbra(&thr, &ad);
        const int key = (atomic_load_explicit(&g_tcflag, RLX) & 1) | (um && ad ? 2 : 0);
        etr_dup_acc_tick(A, key, (double)(t - t_prev) / 1e9, ep - ep_prev, dr - dr_prev, c, um, thr);
        t_prev = t; ep_prev = ep; dr_prev = dr;
        if (g_ab_s && t - t_flip >= (uint64_t)g_ab_s * 1000000000ull) {
            st ^= 1; t_flip = t;
            atomic_store_explicit(&g_ab_state, st, RLX); atomic_store_explicit(&g_tcflag, (uint8_t)(st ? 0 : g_mode), RLX);
        }
        if (t - t_line < 10000000000ull) continue;
        etr_dup_acc_line(A, line, sizeof line);
        const uint64_t h = etr_dup_tc_limit_hits();
        LOG("[dup] census/10s [dup 3.12] (DM_ETR_DUP_TCREC=%d, DM_ETR_DUP_AB=%d s): by the state in effect:%s; limit refusals (=2) %llu (since start %llu)", g_mode,
            g_ab_s, line,
            (unsigned long long)(h - h_last), (unsigned long long)h);
        h_last = h; memset(A, 0, sizeof A); t_line = t;
    }
    return NULL;
}

#if defined(__aarch64__) && !defined(DM_HOST_TEST)
static int patch(uint8_t *base, uint64_t off, const uint32_t *w) {
    const uintptr_t pg = (uintptr_t)getpagesize(), lo = (uintptr_t)(base + off) & ~(pg - 1), hi = ((uintptr_t)(base + off + 16) + pg - 1) & ~(pg - 1);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) return -1;
    memcpy(base + off, w, 16);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[dup] cannot restore RX of patched game text");
    __builtin___clear_cache((char *)(base + off), (char *)(base + off + 16));
    return 0;
}
#endif

int etr_dup_install(uint8_t *base, uint64_t size, uint64_t text_end) {
    if (g_on) return 0;
    g_on = 1;
    const char *why = "";
    const int dead = etr_vkn_gsdead_applied ? etr_vkn_gsdead_applied() : 0;
    g_mode = etr_dup_tc_mode(getenv("DM_ETR_DUP_TCREC"), dead, &why);
    { const char *e = getenv("DM_ETR_DUP_AB"); g_ab_s = e && *e ? atoi(e) : 0; if (g_ab_s < 0 || g_ab_s > 600) g_ab_s = 0; }
    if (g_mode) {
#if defined(__aarch64__) && !defined(DM_HOST_TEST)
        if (!base || size < 0x3322000 || text_end < 0x3322000) { LOG(RED "[dup] tcrec: main image too small: off"); g_mode = 0; goto prof; }
        for (int i = 0; i < ETR_DUP_TC_N; i++)
            if (memcmp(base + etr_dup_tc_site[i], etr_dup_tc_orig[i], 16)) { LOG(RED "[dup] tcrec: main+%#llx is not the expected build: off", (unsigned long long)etr_dup_tc_site[i]); g_mode = 0; goto prof; }
        uint32_t *t = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (t == MAP_FAILED) { LOG(RED "[dup] tcrec: no trampoline page (errno %d): off", errno); g_mode = 0; goto prof; }
        uint32_t off[ETR_DUP_TC_N];
        atomic_store(&g_tcflag, (uint8_t)g_mode);
        etr_dup_tc_build(t, (uint64_t)(uintptr_t)t, (uint64_t)(uintptr_t)base, (uint64_t)(uintptr_t)&g_tcflag, (uint64_t)(uintptr_t)&g_limit_hits, off, dm_cpu_lse());
        if (mprotect(t, 4096, PROT_READ | PROT_EXEC)) { LOG(RED "[dup] tcrec: trampoline mprotect errno %d: off", errno); g_mode = 0; goto prof; }
        __builtin___clear_cache((char *)t, (char *)(t + ETR_DUP_TC_WORDS));
        for (int i = 0; i < ETR_DUP_TC_N; i++) {
            uint32_t w[4]; etr_dup_tc_entry(w, (uint64_t)(uintptr_t)(t + off[i]));
            if (patch(base, etr_dup_tc_site[i], w)) {
                if (i) die("[dup] tcrec: a window patch failed half way");
                LOG(RED "[dup] tcrec: mprotect RW failed: off"); g_mode = 0; goto prof;
            }
        }
#else
        (void)base; (void)size; (void)text_end;
#endif
    }
    LOG("[dup] tcrec [dup 3.12]: DM_ETR_DUP_TCREC=%d (%s): the front end 0x331f420's index counter of the triangle-cull records [ctx+0x258] "
        "(an atomic a surface, ~4200 a frame on the job workers)%s; the query slot [ctx+0x260] untouched", g_mode, why,
        g_mode == 1 ? " skipped, firstIndex 0" : g_mode == 2 ? " kept; surfaces refused a slot at the limit counted" : g_mode == 3 ? " and the record stores skipped" : ": the engine's code");
#if defined(__aarch64__) && !defined(DM_HOST_TEST)
prof:
#endif
    {
        const char *ce = getenv("DM_ETR_DUP_CENSUS"); const int cen = ce && *ce ? atoi(ce) : 0;
        if (!g_mode) g_ab_s = 0;
        g_base = base; g_size = size;
        if (cen || g_ab_s || g_mode == 2) {
            pthread_t th;
            LOG("[dup] census [dup 3.12]: DM_ETR_DUP_CENSUS=%d DM_ETR_DUP_AB=%d: every 2 ms the state (TCREC flag, Umbra adaptive) and the frames, C, draws "
                "and Umbra's accurate-occlusion threshold go to that state; a line every 10 s%s", cen, g_ab_s,
                g_ab_s ? " (our A/B: the TCREC flag flips between its mode and 0)" : "");
            if (!pthread_create(&th, NULL, census_thread, NULL)) pthread_detach(th);
        }
    }
    etr_jobprof_start((uint64_t)(uintptr_t)base);
    return 0;
}
#endif
