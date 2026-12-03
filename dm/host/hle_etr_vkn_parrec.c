// [ETERNAL route B, P3 27.11] The pre-pass and the shading recorded in chunks on several threads (DM_VK_NATIVE_PARREC; plan 8а «[О 27.11]»,
// package 4.11). main = main.raw of update v983040.
//
// What the image does (work/re-native, capstone): the jobs 0x326c610 (pre-pass, RB_Draw_3313f20) and 0x326c720 (shading,
// RB_DrawModelSurfaces 0x334cb80) are the engine's parallel loop: chunk i (taken from an atomic counter, limit {-1, 1} at 0x50084b8: ONE
// chunk in the Switch build) records into context [[arg+0] + 8 i]; chunk 0 does the setup (state defaults, the cull buffers, the clears)
// and the tail of the pass, chunks >= 1 only set targets / viewport / scissor and draw. The surface range of chunk i is [n i, n (i+1))
// clamped to n, the division by the chunk count folded away by the compiler (limit 1): chunks >= 1 are always empty. The shading loop
// (list +0x100008, records +0x80010, 32 bytes) moves a chunk's start past the model of the record before it and extends its end over the
// model it ends in (queries are per model), as the PC build that runs 4 chunks needs. No TLS reads in the loops or their callees.
//
// What we do (=1): the range computation of both functions (0x3314858, 11 words; 0x334ceb4, 14 words) calls pr_range through a trampoline
// (host stack via etr_vkn_stack_stub; x8 / x10 / x13 kept, the flags are dead there). For the engine's own call (chunk 0, after its setup):
// K chunks of the list, each on a SHADOW copy of the engine context (its NVN command buffer -> a chunk recorder of ours, its own vkn_mt pool
// and primary buffer), with the parent's bindings and state forked into it (2.5 / 2.2 / 2.3); chunk 0 of ours on this thread, the others on
// worker threads, each calling the original function with chunk index 1 (setup skipped) and its own range; then the parent's recording is
// split (vkn_mtf_split: part A, the chunks in order, the tail) and the engine's call gets an empty range: its tail (SaveZCull, ReportValue,
// viewport / scissor) records into the tail. GPU order = part A (setup), the chunks in list order, the tail: what one thread recorded.
// Not split (the original range): DM_VK_NATIVE_CULL on with DM_VK_NATIVE_CULL_PARREC=0 (the pre-pass only; [cullperf 29.11] =1 default: split,
// the chunks' cull batches dispatched at the head of the tail), PARREC 0, a recorder that is not ours, a list shorter than DM_VK_NATIVE_PARREC_MIN, the other drawing
// mode (byte [[arg+8]+8] != 0), PROF on, a second split of the same recording, a chunk that could not begin.
// =2: the check on the phone: split on odd frames only, the even ones serial (A/B in one run: timeline / draw lines of both kinds of frame);
// the exact check is the host test (etr_vkn_parrec_test.c: the mock's journal of the split frame = the serial one).
// [5.18 30.11] DM_VK_NATIVE_PARREC_BAL=1 (default): the chunk boundaries by the measured cost, not by an equal count of surfaces. Chunk k always
// runs on the same thread (0 = the engine's, k >= 1 = our worker k) over the same part of the list, so its time per surface (EMA) covers both
// the content of its part and the speed of its thread (a little core); the next split gives each chunk the share that makes all of them end
// together (wake-up delay + surfaces x its time per surface), half way from the old share (no swings), at least a quarter of an equal one.
// Exact: only where the list is cut moves (the chunks stay in list order, part A / chunks / tail as before). =0: equal counts (as P3).
// [5.15з 2.12] DM_VK_NATIVE_PARREC_AFF=1 (default): the shading's worker threads (chunks 1..K-1 of OPAQUE, the longest chain of the frame:
// fast63 had its c2 on a little core 88 % of the time, the pre-pass's c1 on the big one 74 %) may run on the mid and big cores only (an
// affinity MASK of every core whose cpu_capacity is at least half the biggest - no pinning to one core: the scheduler still picks among
// them); set when the worker starts and again when a chunk of it starts on a little core (HyperOS rewrites masks), at most every 500 ms.
// =2: + the pre-pass's workers on the little and mid cores (the big ones left to the shading); =0: as before (the scheduler alone).
// No clocks touched. A device without a little class (no cpu_capacity, or all equal): nothing to do (logged).
// [5.15з] DM_VK_NATIVE_PARREC_BALCLS=1 (default): BAL's time a surface is kept per class of the core a chunk STARTED on, and a split predicts
// each chunk's class by where its thread ran last (the mixed estimate where a class has no measurement yet): a chunk that ran on a little core
// once no longer drags its share down for every later frame on a mid one. =0: one estimate per chunk (5.18).
// [jobs2 3.12] DM_VK_NATIVE_PARREC_STEAL=1 (default): a thread that finished its chunk does not wait - it takes the next untaken PIECE
// of the list (STEAL_N extra pieces, default 2, at the list's end, STEAL_PCT % of it (20), sizes falling); every piece has its own
// recorder, the recording is joined in list order whoever recorded what, so the GPU order is the serial one (host test: the journal).
// The first K pieces are the chunks as before (BAL learns on them only). =0: as before; =2: A/B, steal in even DM_VK_NATIVE_PARREC_AB
// periods (s, default 20) of the monotonic clock. Recorders a pass: ETR_PR_KMAX 6 (one left for the visibility buffer's resolve).
// [jobs2 З 3.12] DM_VK_NATIVE_PARREC_ONJOBS=1 (default 0): no threads of ours; the pieces go to the GAME'S idle workers - the engine
// thread of the split takes pieces itself, an idle group-0 worker in its spin calls our help (hle_etr_jobs2.c, the park trampoline)
// while a split is open, sleepers are woken the engine's way (count down, semaphore up). No job of the engine waits for another job:
// a helper only takes untaken pieces (a counter), the split's thread waits only for pieces already being recorded (running, never
// queued), so the wait always ends. Needs the park patch (else: own threads, logged). =2: A/B (own threads kept), on-jobs in even periods.
// [5.11 30.11] the phase timeline (always on, a few clock reads a split; "[vkn] parrec/10s phases"): when each chunk phase starts and ends,
// ms from the frame start (MAIN's begin), which engine thread runs it, each chunk's wake-up / run time / surfaces, and per frame whether the
// pre-pass and the shading phases overlap (run Д7: why the two phases go one after the other).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <time.h>
int sched_getcpu(void);   // [fast55] (bionic declares it under _GNU_SOURCE only)
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_mtf.h"
#include "hle_etr_vkn_ctx.h"
#include "hle_etr_vkn_rec.h"
#include "hle_etr_vkn_rec_ops.h"
#include "hle_etr_vkn_state.h"
#include "hle_etr_vkn_draw.h"
#include "hle_etr_vkn_stack.h"
#include "hle_etr_vkn_parrec.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { CTX_GLOBALS = 0x788ab20, CTX_BYTES = 0x998, C_CB = 0x6c8, CB_SLOT0 = 0x738, CB_SLOT1 = 0x868, ARG_COPY = 0x180,
       F_PRE = 0x3313f20, F_OP = 0x334cb80, S_PRE = 0x3314858, S_OP = 0x334ceb4, N_PRE = 11, N_OP = 14,
       L_PRE_N = 0x300028, L_OP_N = 0x100008, PARENT_PRE = 5, PARENT_OP = 7 };
static const uint32_t k_orig_pre[N_PRE] = {0xb869690b, 0x1b1b7d6c, 0xb8696909, 0x6b09019f, 0xb86e690d, 0x1a89b189, 0x1100076c, 0x1b0c7d6b, 0x6b0d017f, 0xb86e691f, 0x1a8db16b};
static const uint32_t k_orig_op[N_OP] = {0x52800108, 0x72a00208, 0x11000669, 0xf94065ae, 0x8b0801ca, 0xb940014b, 0xb9400148, 0x1b137d6c, 0x1b097d69, 0xb940014b, 0x6b08019f,
                                         0x1a88b188, 0x6b0b013f, 0x1a8bb129};
static const char *const k_game[ETR_CTX_GAME] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                                 "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};

// the frame side (hle_etr_vkn_frame.c)
void etr_vkn_frame_shadow(int i, uint64_t cb0, uint64_t cb1);
etr_vkn_rec *etr_vkn_rec_chunk_begin(etr_vkn_rec *p, int i);
void etr_vkn_rec_chunk_start(etr_vkn_rec *r) __attribute__((weak));   // [5.15з 2.12] its visibility begin, on the chunk's thread
int etr_vkn_rec_chunk_end(etr_vkn_rec *r, etr_vkn_rec *p);
int etr_vkn_rec_split(etr_vkn_rec *p, const uint32_t *ins, uint32_t n, uint32_t tail);
uint64_t etr_vkn_rec_serial(etr_vkn_rec *r);
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
int vkn_mprof_level(void) __attribute__((weak));
int etr_vkn_ncull_mode(void) __attribute__((weak));   // [3.15б] its pre-pass packets are gathered from DEPTH_OCCLUSION's recorder: no pre-pass split while it runs
int etr_vkn_ncull_par(void) __attribute__((weak));    // [cullperf 29.11] =1: the chunks note their own batches, dispatched in the tail (below)
int etr_vkn_ncull_chunks_flush(int parent, const uint32_t *chunk_ctx, uint32_t n, VkCommandBuffer tail_cb) __attribute__((weak));
void etr_vkn_vbr_split_begin(int w, uint32_t K) __attribute__((weak));            // [5.20 V1 2.12] hle_etr_vkn_vbr.c
int etr_vkn_vbr_split_end(int w, etr_vkn_rec *p, uint32_t K) __attribute__((weak));

typedef void (*rb_fn)(void *job, void *arg);
typedef struct {   // the job struct the loop reads (as 0x326c610 builds it): +0 -> 16 zero bytes, +8 -> {1, counter}, +0x10 i, +0x14 limit, +0x18 / +0x1c 0
    uint64_t blk_ptr, cnt_ptr; int32_t i, limit; uint32_t z18, z1c;
    uint64_t pad[4];
    uint64_t blk[2]; uint32_t cnt[2];
} pr_job;
typedef struct pr_chunk {
    pr_job job __attribute__((aligned(16)));
    uint8_t arg[ARG_COPY] __attribute__((aligned(16)));
    uint64_t ctxarr[2];
    uint8_t *shadow;                // CTX_BYTES (+ slack), mmap'd once
    int idx; int32_t start, end;
    etr_vkn_rec *rec;
    // the worker
    pthread_t th; pthread_mutex_t mu; pthread_cond_t cv; int go, done, stop, started; int which;
    uint64_t ns;                    // its time in the engine function
    uint64_t t_beg, t_end;          // [5.11] when it ran (CLOCK_MONOTONIC ns)
    uint64_t cpu_ns; int core0, core1;   // [fast55 30.11] its thread's CPU time over the run (CLOCK_THREAD_CPUTIME_ID), the core at its start / end
    uint64_t aff_ns;                     // [5.15з] when its mask was set last
    int by;                              // [jobs2] who recorded this piece: 0 the engine's thread, k our worker k, -1 a game worker (ONJOBS)
} pr_chunk;
static pr_chunk g_ch[ETR_PR_SPLITS][ETR_PR_KMAX];
static const uint8_t *_Atomic g_engine[ETR_CTX_REC];   // the shadow a chunk recorder works on (while its chunk records)
static uint8_t *g_base; static uint64_t g_size;
static int g_mode, g_k = 3, g_min = 256, g_which = 3, g_on;
// [jobs2 3.12] the pieces (STEAL) and the game's workers (ONJOBS): per pass the open split's piece count, the next untaken piece, pieces
// being recorded by helpers, open (helpers may come)
static int g_steal = 1, g_steal_n = 2, g_steal_pct = 20, g_onjobs, g_ab_s = 20, g_onjobs_ok;
static _Atomic int g_pm[ETR_PR_SPLITS], g_pnext[ETR_PR_SPLITS], g_pin[ETR_PR_SPLITS], g_popen[ETR_PR_SPLITS];
static _Atomic uint64_t c_pieces[2], c_stolen[2], c_stolen_eng[2], c_help_pieces[2], c_help_calls, c_help_woken, c_onjobs_splits[2], c_wait_ns[2];
int etr_j2_help_install(void *fn) __attribute__((weak));   // hle_etr_jobs2.c
void etr_j2_help_flag(int on) __attribute__((weak));
int etr_j2_wake(int n) __attribute__((weak));
static int ab_on(int mode) {   // =1 on, =2 even periods of the monotonic clock
    if (mode != 2) return mode == 1;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ((ts.tv_sec / (g_ab_s > 0 ? g_ab_s : 20)) & 1) == 0;
}
static rb_fn g_fn[2];
static _Atomic int g_busy[2];
static uint64_t g_last_serial[2];
// census
enum { R_OFF, R_SMALL, R_FLAG, R_PARENT, R_BUSY, R_TWICE, R_BEGIN, R_SPLIT, R_ODD, R_CULL, R_N };
static const char *const k_why[R_N] = {"off", "short list", "other mode", "not our recorder", "busy", "second split", "chunk not begun", "split refused", "=2 serial frame", "compute cull on (3.15b: its packets are DEPTH_OCCLUSION's)"};
static _Atomic uint64_t c_calls[2], c_splits[2], c_chunks[2], c_surf[2], c_not[2][R_N], c_wall_ns[2], c_sum_ns[2], c_lost;

const uint8_t *etr_ctx_engine(int i) {
    if (i >= 0 && i < ETR_CTX_GAME) return g_base ? (const uint8_t *)(uintptr_t)__atomic_load_n((const uint64_t *)(g_base + CTX_GLOBALS + 8 * i), __ATOMIC_ACQUIRE) : NULL;
    return i >= 0 && i < ETR_CTX_REC ? atomic_load_explicit(&g_engine[i], memory_order_acquire) : NULL;
}
const char *etr_ctx_name(int i) {
    static char nm[ETR_CTX_ALL][32];
    if (i < 0 || i >= ETR_CTX_ALL) return "?";
    if (i < ETR_CTX_GAME) return k_game[i];
    if (!nm[i][0]) {
        if (i < ETR_CTX_REC) snprintf(nm[i], sizeof nm[i], "%s#%d", k_game[(i - ETR_CTX_CHUNK0) / ETR_PR_KMAX ? PARENT_OP : PARENT_PRE], (i - ETR_CTX_CHUNK0) % ETR_PR_KMAX + 1);
        else snprintf(nm[i], sizeof nm[i], "%s.tail", k_game[i - ETR_CTX_TAIL0 ? PARENT_OP : PARENT_PRE]);
    }
    return nm[i];
}
int etr_vkn_parrec_mode(void) { return g_on ? g_mode : 0; }

// the original range of the loop (32-bit products, signed compares, as the code)
static uint64_t orig_range(int32_t n, int32_t i) {
    const int32_t a = (int32_t)((uint32_t)n * (uint32_t)i), b = (int32_t)((uint32_t)n * (uint32_t)(i + 1));
    const int32_t s = a < n ? a : n, e = b < n ? b : n;
    return (uint32_t)s | (uint64_t)(uint32_t)e << 32;
}
// [fast55 30.11] the CPU a chunk got: its thread's CPU time against its wall time (less = it waited for a core or a lock) and the class of
// the core it started on (by /sys/.../cpu_capacity: small < half the biggest, big = the biggest, mid between; no file = all "big")
static uint64_t thread_cpu_ns(void) { struct timespec ts; return clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) ? 0 : (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
enum { CORE_MAX = 16 };
static uint8_t g_core_cls[CORE_MAX]; static pthread_once_t g_core_once = PTHREAD_ONCE_INIT;
static uint32_t g_mask_fast, g_mask_slow; static int g_nlittle;   // [5.15з] cores of class mid / big; little / mid; how many little ones
static void core_classes(void) {
    int cap[CORE_MAX], mx = 0;
    for (int i = 0; i < CORE_MAX; i++) {
        char p[80]; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpu_capacity", i);
        FILE *f = fopen(p, "r"); cap[i] = 0;
        if (f) { if (fscanf(f, "%d", &cap[i]) != 1) cap[i] = 0; fclose(f); }
        if (cap[i] > mx) mx = cap[i];
    }
    for (int i = 0; i < CORE_MAX; i++) g_core_cls[i] = !mx || !cap[i] || cap[i] >= mx ? 2 : cap[i] * 2 < mx ? 0 : 1;
    const long nc = sysconf(_SC_NPROCESSORS_CONF);   // [5.15з] the affinity masks (only cores that exist; any little one makes the masks useful)
    for (int i = 0; i < CORE_MAX && i < nc; i++) {
        if (g_core_cls[i] >= 1) g_mask_fast |= 1u << i;
        if (g_core_cls[i] <= 1) g_mask_slow |= 1u << i;
        if (g_core_cls[i] == 0) g_nlittle++;
    }
}
static int core_cls(int core) { pthread_once(&g_core_once, core_classes); return core >= 0 && core < CORE_MAX ? g_core_cls[core] : 2; }
static void aff_check(pr_chunk *c, int core);
static void run_chunk(pr_chunk *c) {
    c->core0 = sched_getcpu(); const uint64_t c0 = thread_cpu_ns();
    if (c->by > 0 && c->by == c->idx - (ETR_CTX_CHUNK0 + c->which * ETR_PR_KMAX)) aff_check(c, c->core0);   // [5.15з] (a worker of the shading found on a little core: its mask again); [jobs2] only on its own worker (never a game thread's mask)
    const uint64_t t0 = vkn_now_ns();
    if (etr_vkn_rec_chunk_start && c->rec) etr_vkn_rec_chunk_start(c->rec);   // [5.15з] (DM_VK_NATIVE_PARREC_VISBEGIN: the chunks' feedback at once)
    g_fn[c->which](&c->job, c->arg);
    const uint64_t t1 = vkn_now_ns();
    const uint64_t c1 = thread_cpu_ns(); c->core1 = sched_getcpu();
    c->ns = t1 - t0; c->t_beg = t0; c->t_end = t1; c->cpu_ns = c1 > c0 ? c1 - c0 : 0;
}

// ---- [5.18 30.11] the chunk boundaries by cost (DM_VK_NATIVE_PARREC_BAL; the header). Only the split holding g_busy[w] touches pass w's state.
static int g_bal = 1;
static double g_frac[ETR_PR_SPLITS][ETR_PR_KMAX];                                      // the share of the list of chunk k (sums to 1)
static double g_rate[ETR_PR_SPLITS][ETR_PR_KMAX], g_wake[ETR_PR_SPLITS][ETR_PR_KMAX];  // ns a surface; ns from the go to its start (EMA; 0 = none yet)
static int g_balcls = 1;                                                               // [5.15з] DM_VK_NATIVE_PARREC_BALCLS (the header)
static double g_crate[ETR_PR_SPLITS][ETR_PR_KMAX][3];                                  // [5.15з] ns a surface by the class of the core it started on (0 = none yet)
static int g_ccls[ETR_PR_SPLITS][ETR_PR_KMAX];                                         // [5.15з] the class its thread ended on last time (the next run's guess)
static int g_bal_k[ETR_PR_SPLITS];                                                      // the K the shares are for (another K: equal again)
// b[0..K]: chunk k = [b[k], b[k+1]); equal counts until the shares of this K are known
static void bal_bounds(int w, int32_t n, int K, int32_t *b) {
    b[0] = 0; b[K] = n;
    if (!g_bal || g_bal_k[w] != K) { for (int k = 1; k < K; k++) b[k] = (int32_t)((int64_t)n * k / K); return; }
    double acc = 0;
    for (int k = 1; k < K; k++) {
        acc += g_frac[w][k - 1];
        int32_t v = (int32_t)(acc * (double)n + 0.5);
        if (v < b[k - 1]) v = b[k - 1];
        if (v > n) v = n;
        b[k] = v;
    }
}
// the split's measurements -> the next split's shares (t_go: when the workers were told to start)
static void bal_learn(int w, int K, int32_t n, uint64_t t_go) {
    if (!g_bal || n <= 0) return;
    if (g_bal_k[w] != K) { for (int k = 0; k < ETR_PR_KMAX; k++) { g_frac[w][k] = k < K ? 1.0 / K : 0; g_rate[w][k] = g_wake[w][k] = 0; g_crate[w][k][0] = g_crate[w][k][1] = g_crate[w][k][2] = 0; } g_bal_k[w] = K; }
    for (int k = 0; k < K; k++) {
        const pr_chunk *c = &g_ch[w][k];
        const int32_t cnt = c->end - c->start;
        g_ccls[w][k] = core_cls(c->core1);   // [5.15з] (where its thread is likely to wake next time)
        if (cnt < 8) continue;   // (too few surfaces to say anything: the old estimate stays)
        double r = (double)c->ns / cnt; const double wk = c->t_beg > t_go ? (double)(c->t_beg - t_go) : 0;
        const double r1 = r;
        const double r0 = g_rate[w][k];
        if (r0 > 0) { if (r > 2 * r0) r = 2 * r0; if (r < r0 / 2) r = r0 / 2; r = 0.75 * r0 + 0.25 * r; }   // (one slow frame - a pipeline built - moves it a little)
        g_rate[w][k] = r;
        g_wake[w][k] = g_wake[w][k] > 0 ? 0.75 * g_wake[w][k] + 0.25 * wk : wk;
        double *cr = &g_crate[w][k][core_cls(c->core0)], rc = r1;   // [5.15з] the same EMA, per class of its start core
        if (*cr > 0) { if (rc > 2 * *cr) rc = 2 * *cr; if (rc < *cr / 2) rc = *cr / 2; rc = 0.75 * *cr + 0.25 * rc; }
        *cr = rc;
    }
    double inv = 0, wr = 0, rt[ETR_PR_KMAX];
    for (int k = 0; k < K; k++) {
        rt[k] = g_rate[w][k];
        if (g_balcls) { const int gc = g_ccls[w][k] >= 0 && g_ccls[w][k] <= 2 ? g_ccls[w][k] : 2; const double cr = g_crate[w][k][gc]; if (cr > 0) rt[k] = cr; }   // [5.15з] the guessed class's own estimate
        if (!(rt[k] > 0)) return;
        inv += 1.0 / rt[k]; wr += g_wake[w][k] / rt[k];
    }
    const double T = ((double)n + wr) / inv, lo = 0.25 / K;   // all chunks end at T: n_k = (T - wake_k) / rate_k, sum n_k = n
    double f[ETR_PR_KMAX], s = 0;
    for (int k = 0; k < K; k++) { double v = (T - g_wake[w][k]) / rt[k] / (double)n; if (v < lo) v = lo; f[k] = v; s += v; }
    double s2 = 0;
    for (int k = 0; k < K; k++) { g_frac[w][k] = 0.5 * g_frac[w][k] + 0.5 * f[k] / s; s2 += g_frac[w][k]; }
    for (int k = 0; k < K; k++) g_frac[w][k] /= s2;
}

// ---- [5.11 30.11] the phase timeline (the header): one record a split, folded into the 10 s window under g_ph_mu
uint64_t etr_vkn_frame_cpu_t0(uint64_t *ep) __attribute__((weak));   // hle_etr_vkn_frame.c: MAIN's begin of the frame being recorded
enum { PH_TH = 8 };
static __thread int t_eth = -1;
static _Atomic int g_neth;
static pthread_mutex_t g_ph_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_ethn[PH_TH][16];   // (under g_ph_mu)
static int eth_idx(void) {   // a small number of the engine thread that runs a phase (its name kept)
    if (t_eth >= 0) return t_eth;
    int i = atomic_fetch_add(&g_neth, 1);
    if (i >= PH_TH) i = PH_TH - 1;
    else { char nm[16] = {0}; prctl(PR_GET_NAME, nm, 0, 0, 0); pthread_mutex_lock(&g_ph_mu); memcpy(g_ethn[i], nm, sizeof nm); g_ethn[i][15] = 0; pthread_mutex_unlock(&g_ph_mu); }
    t_eth = i; return i;
}
typedef struct { int valid, eth, K; uint64_t t_in, t_go, t_out, f0, ep_in, ep_out; uint64_t beg[ETR_PR_KMAX], end[ETR_PR_KMAX]; int32_t b[ETR_PR_KMAX + 1];
                 uint64_t cpu[ETR_PR_KMAX]; int core0[ETR_PR_KMAX], core1[ETR_PR_KMAX]; int nt; uint64_t tend[ETR_PR_KMAX]; } ph_rec;   // [fast55] each chunk's CPU time, cores
static ph_rec g_ph_last[ETR_PR_SPLITS]; static int g_ph_paired[ETR_PR_SPLITS];
typedef struct { double s, mx; uint64_t n; } ph_acc;
static void pa(ph_acc *a, double v) { a->s += v; if (!a->n || v > a->mx) a->mx = v; a->n++; }
static double pav(const ph_acc *a) { return a->n ? a->s / (double)a->n : 0.0; }
typedef struct { uint64_t n, straddle, noframe, eth[PH_TH]; ph_acc in, out, wall, spread, wake[ETR_PR_KMAX], dur[ETR_PR_KMAX], surf[ETR_PR_KMAX]; int K;
                 ph_acc oncpu[ETR_PR_KMAX]; uint64_t cls[ETR_PR_KMAX][3], moved[ETR_PR_KMAX]; } ph_win;   // [fast55] on-CPU ms, start core class, core changed
static struct { ph_win w[ETR_PR_SPLITS]; uint64_t pairs, op_first, same_th; ph_acc ov, gap; } PH;
static void ph_note(int w, const ph_rec *r) {
    pthread_mutex_lock(&g_ph_mu);
    ph_win *q = &PH.w[w];
    q->n++; q->eth[r->eth]++; q->K = r->K;
    if (r->ep_out != r->ep_in) q->straddle++;
    if (r->f0 && r->f0 <= r->t_in) { pa(&q->in, (double)(r->t_in - r->f0) / 1e6); pa(&q->out, (double)(r->t_out - r->f0) / 1e6); } else q->noframe++;
    pa(&q->wall, (double)(r->t_out - r->t_in) / 1e6);
    double mx = 0, sum = 0, tmx = 0, tsum = 0;
    for (int t = 0; t < r->nt; t++) { const double fin = r->tend[t] > r->t_go ? (double)(r->tend[t] - r->t_go) / 1e6 : 0.0; if (fin > tmx) tmx = fin; tsum += fin; }   // [jobs2]
    for (int k = 0; k < r->K; k++) {
        pa(&q->wake[k], r->beg[k] > r->t_go ? (double)(r->beg[k] - r->t_go) / 1e6 : 0.0); pa(&q->dur[k], (double)(r->end[k] - r->beg[k]) / 1e6); pa(&q->surf[k], (double)(r->b[k + 1] - r->b[k]));
        pa(&q->oncpu[k], (double)r->cpu[k] / 1e6); q->cls[k][core_cls(r->core0[k])]++; if (r->core0[k] != r->core1[k]) q->moved[k]++;   // [fast55]
        const double fin = r->end[k] > r->t_go ? (double)(r->end[k] - r->t_go) / 1e6 : 0.0; if (fin > mx) mx = fin; sum += fin;
    }
    if (r->nt) pa(&q->spread, tmx - tsum / r->nt);   // [jobs2] the last thread's end against the threads' mean end (ms after the go): what uneven ends cost
    else if (r->K) pa(&q->spread, mx - sum / r->K);   // the last chunk's end against the chunks' mean end (ms after the go): what uneven chunks cost
    // the pair: this split and the other pass's last one not paired yet, within 100 ms of each other (one frame's two phases)
    g_ph_last[w] = *r; g_ph_paired[w] = 0;
    const ph_rec *o = &g_ph_last[1 - w];
    if (o->valid && !g_ph_paired[1 - w] && (o->t_in > r->t_in ? o->t_in - r->t_in : r->t_in - o->t_in) < 100000000ull) {
        const ph_rec *pre = w ? o : r, *op = w ? r : o, *first = pre->t_in <= op->t_in ? pre : op, *second = first == pre ? op : pre;
        const uint64_t lo = pre->t_in > op->t_in ? pre->t_in : op->t_in, hi = pre->t_out < op->t_out ? pre->t_out : op->t_out;
        PH.pairs++; if (op->t_in < pre->t_in) PH.op_first++;
        if (pre->eth == op->eth) PH.same_th++;
        pa(&PH.ov, hi > lo ? (double)(hi - lo) / 1e6 : 0.0);
        pa(&PH.gap, ((double)second->t_in - (double)first->t_out) / 1e6);
        g_ph_paired[0] = g_ph_paired[1] = 1;
    }
    pthread_mutex_unlock(&g_ph_mu);
}
void *etr_vkn_direct_hook(void *hook) __attribute__((weak));               // [1.1b 27.11] hle_etr_vkn_direct.c
int etr_vkn_direct_host_attr(pthread_attr_t *a) __attribute__((weak));
int etr_vkn_direct_adopt_host(void) __attribute__((weak));
// ---- [5.15з 2.12] DM_VK_NATIVE_PARREC_AFF (the header): the workers' core masks
static int g_aff = 1;
static _Atomic uint64_t c_aff_set, c_aff_fail, c_aff_little;
static uint32_t aff_mask(const pr_chunk *c) {   // 0 = leave it to the scheduler
    pthread_once(&g_core_once, core_classes);
    if (!g_aff || !g_nlittle || c->idx < 0) return 0;
    if (c->which == 1) return g_mask_fast;
    return g_aff == 2 ? g_mask_slow : 0;
}
static void aff_apply(pr_chunk *c) {
    const uint32_t m = aff_mask(c); if (!m) return;
    const unsigned long ms = m;   // (the raw call: bionic hides cpu_set_t / sched_setaffinity without _GNU_SOURCE)
    c->aff_ns = vkn_now_ns();
    if (syscall(__NR_sched_setaffinity, 0, sizeof ms, &ms)) atomic_fetch_add_explicit(&c_aff_fail, 1, RLX); else atomic_fetch_add_explicit(&c_aff_set, 1, RLX);
}
static void aff_check(pr_chunk *c, int core) {   // on the chunk's own thread (a worker; chunk 0 is the engine's thread: never)
    if (!c->started || !g_aff || core < 0) return;
    const uint32_t m = aff_mask(c); if (!m || core >= CORE_MAX || (m >> core & 1)) return;
    atomic_fetch_add_explicit(&c_aff_little, 1, RLX);
    if (vkn_now_ns() - c->aff_ns >= 500000000ull) aff_apply(c);
}
// [jobs2 З] the help flag of the game's idle workers: up while any pass is open (both passes may split at once on two threads)
static pthread_mutex_t g_help_mu = PTHREAD_MUTEX_INITIALIZER; static int g_help_users;
static void help_users(int d) {
    pthread_mutex_lock(&g_help_mu); g_help_users += d; if (etr_j2_help_flag) etr_j2_help_flag(g_help_users > 0); pthread_mutex_unlock(&g_help_mu);
}
static int steal_loop(int w, int who);
// Called by an idle group-0 worker of the game from its spin (hle_etr_jobs2.c) while the flag is up: the untaken pieces of the open
// passes, recorded on this thread (its 2 MB stack, as the chunk 0 the engine's thread records); 1 = it did some.
int etr_vkn_parrec_help(void);
int etr_vkn_parrec_help(void) {
    ETR_VKN_CALLER_SCOPE();
    int did = 0;
    for (int w = 0; w < ETR_PR_SPLITS; w++) {
        if (!atomic_load_explicit(&g_popen[w], memory_order_acquire)) continue;
        atomic_fetch_add_explicit(&g_pin[w], 1, memory_order_seq_cst);
        if (atomic_load_explicit(&g_popen[w], memory_order_seq_cst)) did += steal_loop(w, -1);
        atomic_fetch_sub_explicit(&g_pin[w], 1, memory_order_seq_cst);
    }
    if (did) atomic_fetch_add_explicit(&c_help_calls, 1, RLX);
    return did > 0;
}
// [jobs2] take untaken pieces of pass w until none is left (who: the thread's number for the census); the pieces done
static int steal_loop(int w, int who) {
    int n = 0;
    for (;;) {
        const int j = atomic_fetch_add(&g_pnext[w], 1);
        if (j >= atomic_load(&g_pm[w])) return n;
        pr_chunk *c = &g_ch[w][j]; c->by = who; run_chunk(c); n++;
    }
}
static void *worker(void *a) {
    pr_chunk *c = a;
    aff_apply(c);   // [5.15з]
    // [1.1b 27.11] DM_VK_NATIVE_DIRECT=1: this thread runs the game's drawing code and our NVN entries straight on its stack (no big-stack
    // wrapper, no stub): a stack the size of the biggest guest thread's, registered as this thread's host stack
    if (etr_vkn_direct_adopt_host) etr_vkn_direct_adopt_host();
    pthread_mutex_lock(&c->mu);
    for (;;) {
        while (!c->go && !c->stop) pthread_cond_wait(&c->cv, &c->mu);
        if (c->stop) break;
        c->go = 0;
        pthread_mutex_unlock(&c->mu);
        c->by = c->idx - (ETR_CTX_CHUNK0 + c->which * ETR_PR_KMAX);
        run_chunk(c);
        steal_loop(c->which, c->by);   // [jobs2] (nothing to take without STEAL: the counter starts at the piece count)
        pthread_mutex_lock(&c->mu);
        c->done = 1; pthread_cond_broadcast(&c->cv);
    }
    pthread_mutex_unlock(&c->mu);
    return NULL;
}
static int note_not(int w, int why, int32_t n, int32_t i, uint64_t *out) { atomic_fetch_add_explicit(&c_not[w][why], 1, RLX); *out = orig_range(n, i); return 0; }

// The split of one call (the engine's chunk 0, after its setup). 1 = done (*out = an empty range); 0 = not split (*out = the original).
static int split(int w, uint8_t *job, uint8_t *arg, const uint8_t *list, int32_t i, int32_t n, uint64_t *out) {
    if (!g_on || !g_mode || !(g_which & (1 << w))) return note_not(w, R_OFF, n, i, out);
    if (i != 0 || n < g_min) return note_not(w, R_SMALL, n, i, out);
    const int cull = w == 0 && etr_vkn_ncull_mode && etr_vkn_ncull_mode();
    if (cull && !(etr_vkn_ncull_par && etr_vkn_ncull_par() && etr_vkn_ncull_chunks_flush)) return note_not(w, R_CULL, n, i, out);   // [cullperf] =0: as before
    const uint8_t *flags = *(const uint8_t *const *)(arg + 8);
    if (w == 1 && flags && flags[8]) return note_not(w, R_FLAG, n, i, out);   // (the other drawing mode of the shading: chunks >= 1 draw nothing there)
    const uint8_t *ctx0 = (const uint8_t *)(uintptr_t)**(const uint64_t *const *)arg;
    const uint64_t cbv = ctx0 ? *(const uint64_t *)(ctx0 + C_CB) : 0;
    etr_vkn_rec *p = cbv ? etr_vkn_rec_cur((void *)(uintptr_t)cbv) : NULL;
    const int pi = p ? etr_vkn_rec_ctx_index(p) : -1;
    if (!p || pi < 0 || pi >= ETR_CTX_GAME || (cbv - (uint64_t)(uintptr_t)ctx0 != CB_SLOT0 && cbv - (uint64_t)(uintptr_t)ctx0 != CB_SLOT1)) return note_not(w, R_PARENT, n, i, out);
    if (g_mode == 2 && etr_vkn_frame_presents && !(etr_vkn_frame_presents() & 1)) return note_not(w, R_ODD, n, i, out);
    const uint64_t ser = etr_vkn_rec_serial(p);
    if (ser == g_last_serial[w]) return note_not(w, R_TWICE, n, i, out);
    int z = 0;
    if (!atomic_compare_exchange_strong(&g_busy[w], &z, 1)) return note_not(w, R_BUSY, n, i, out);
    const uint64_t t0 = vkn_now_ns();
    ph_rec ph; memset(&ph, 0, sizeof ph);   // [5.11] the phase timeline
    ph.t_in = t0; ph.eth = eth_idx(); ph.f0 = etr_vkn_frame_cpu_t0 ? etr_vkn_frame_cpu_t0(&ph.ep_in) : 0;
    // [jobs2] T chunks (the engine's thread + T-1 workers), S pieces more that a finished thread takes (STEAL), K = T + S recorders;
    // ONJOBS: K equal pieces for whoever comes (the engine's thread and the game's idle workers)
    const int onj = g_onjobs_ok && ab_on(g_onjobs), T = g_k, stl = ab_on(g_steal);
    if (g_steal == 2 || g_onjobs == 2) {   // [jobs2] the A/B: one line at each change (the census windows are matched by it)
        static int last = -1; const int now = stl | onj << 1;
        if (now != last) { last = now; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
            LOG("[vkn] parrec A/B [jobs2]: STEAL %s, ONJOBS %s from monotonic %lld s (every DM_VK_NATIVE_PARREC_AB=%d s)", stl ? "ON" : "off", onj ? "ON" : "off", (long long)ts.tv_sec, g_ab_s); }
    }
    int S = stl ? g_steal_n : 0;
    if (T + S > ETR_PR_KMAX - 1) S = ETR_PR_KMAX - 1 - T;   // (one recorder left for the visibility buffer's resolve)
    if (S < 0) S = 0;
    const int K = T + S;
    int32_t bnd[ETR_PR_KMAX + 1], nbase = n;
    if (onj) { for (int k = 0; k <= K; k++) bnd[k] = (int32_t)((int64_t)n * k / K); }   // (no thread of a piece known before: equal counts)
    else if (!S) bal_bounds(w, n, T, bnd);   // [5.18] the boundaries (equal counts at BAL=0)
    else {   // the chunks over the list's first (100 - STEAL_PCT) %, by BAL; the pieces over the rest, sizes falling S, S-1, .., 1
        nbase = n - (int32_t)((int64_t)n * g_steal_pct / 100);
        bal_bounds(w, nbase, T, bnd);
        const int sw = S * (S + 1) / 2; int acc = 0;
        for (int j = 0; j < S; j++) { acc += S - j; bnd[T + j + 1] = nbase + (int32_t)((int64_t)(n - nbase) * acc / sw); }
        bnd[K] = n;
    }
    uint32_t ins[ETR_PR_KMAX]; int nb = 0;
    const VkCommandBuffer pcb = etr_vkn_rec_cb(p);
    for (int k = 0; k < K; k++) {
        pr_chunk *c = &g_ch[w][k];
        memcpy(c->shadow, ctx0, CTX_BYTES);
        *(uint64_t *)(c->shadow + C_CB) = (uint64_t)(uintptr_t)c->shadow + (cbv - (uint64_t)(uintptr_t)ctx0);
        c->ctxarr[0] = (uint64_t)(uintptr_t)ctx0; c->ctxarr[1] = (uint64_t)(uintptr_t)c->shadow;
        memcpy(c->arg, arg, ARG_COPY);
        *(uint64_t *)c->arg = (uint64_t)(uintptr_t)c->ctxarr;
        memset(&c->job, 0, sizeof c->job);
        c->job.blk_ptr = (uint64_t)(uintptr_t)c->job.blk; c->job.cnt_ptr = (uint64_t)(uintptr_t)c->job.cnt;
        c->job.cnt[0] = 1; c->job.cnt[1] = 2; c->job.i = 1; c->job.limit = 2;   // chunk 1 of 2: no setup / tail, the next fetch ends the loop
        c->start = bnd[k]; c->end = bnd[k + 1];
        atomic_store_explicit(&g_engine[c->idx], c->shadow, memory_order_release);
        c->rec = etr_vkn_rec_chunk_begin(p, c->idx);
        if (!c->rec) break;
        const VkCommandBuffer cb = etr_vkn_rec_cb(c->rec); const uint64_t rid = etr_vkn_rec_serial(c->rec);
        etr_vkn_ops_fork(pi, c->idx, cb, rid); etr_vkn_state_fork(pi, c->idx); etr_vkn_draw_fork(pi, c->idx, (void *)cb, rid);
        ins[nb++] = (uint32_t)c->idx;
    }
    if (nb < K) {   // a chunk recorder could not begin: the ones begun end empty, nothing is split (their buffers are dropped at their next begin)
        for (int k = 0; k < nb; k++) { etr_vkn_rec_chunk_end(g_ch[w][k].rec, p); g_ch[w][k].rec = NULL; }
        atomic_store(&g_busy[w], 0);
        (void)pcb;
        return note_not(w, R_BEGIN, n, i, out);
    }
    if (etr_vkn_vbr_split_begin) etr_vkn_vbr_split_begin(w, (uint32_t)K);   // [5.20 V1 2.12] the frame's table of covered OPAQUE draws
    const uint64_t t_go = vkn_now_ns();
    atomic_store(&g_pm[w], K);
    if (!onj) {
        atomic_store(&g_pnext[w], T);   // [jobs2] the pieces after the chunks: whoever finishes first
        for (int k = 1; k < T; k++) {
            pr_chunk *c = &g_ch[w][k];
            pthread_mutex_lock(&c->mu); c->done = 0; c->go = 1; pthread_cond_signal(&c->cv); pthread_mutex_unlock(&c->mu);
        }
        g_ch[w][0].by = 0; run_chunk(&g_ch[w][0]);
        steal_loop(w, 0);
        for (int k = 1; k < T; k++) {
            pr_chunk *c = &g_ch[w][k];
            pthread_mutex_lock(&c->mu); while (!c->done) pthread_cond_wait(&c->cv, &c->mu); pthread_mutex_unlock(&c->mu);
        }
    } else {   // [jobs2 З] the game's idle workers help; we wait only for pieces they are recording
        atomic_store(&g_pnext[w], 0); atomic_store(&g_pin[w], 0);
        atomic_store_explicit(&g_popen[w], 1, memory_order_seq_cst);
        help_users(1);
        atomic_fetch_add_explicit(&c_help_woken, (uint64_t)(etr_j2_wake ? etr_j2_wake(K - 1) : 0), RLX);
        steal_loop(w, 0);
        atomic_store_explicit(&g_popen[w], 0, memory_order_seq_cst);
        help_users(-1);
        const uint64_t tw = vkn_now_ns();
        while (atomic_load_explicit(&g_pin[w], memory_order_seq_cst)) sched_yield();   // (claimed pieces only: being recorded, they end)
        atomic_fetch_add_explicit(&c_wait_ns[w], vkn_now_ns() - tw, RLX); atomic_fetch_add_explicit(&c_onjobs_splits[w], 1, RLX);
    }
    uint64_t sum = 0;
    for (int k = 0; k < K; k++) {
        const pr_chunk *c = &g_ch[w][k]; sum += c->ns;
        if (k >= T || onj) { if (c->by != k) atomic_fetch_add_explicit(&c_stolen[w], 1, RLX); if (c->by == 0 && k) atomic_fetch_add_explicit(&c_stolen_eng[w], 1, RLX);
                             if (c->by < 0) atomic_fetch_add_explicit(&c_help_pieces[w], 1, RLX); }
    }
    atomic_fetch_add_explicit(&c_pieces[w], (uint64_t)K, RLX);
    for (int k = 0; k < K; k++) { etr_vkn_rec_chunk_end(g_ch[w][k].rec, p); g_ch[w][k].rec = NULL; }
    // [5.20 V1 2.12] the resolve of the covered draws (hle_etr_vkn_vbr.h): its recorder FIRST among the chunks (after part A's setup and clears)
    uint32_t ins2[ETR_PR_KMAX + 1]; uint32_t n2 = 0;
    { const int rx = etr_vkn_vbr_split_end ? etr_vkn_vbr_split_end(w, p, (uint32_t)K) : -1; if (rx >= 0) ins2[n2++] = (uint32_t)rx; }
    for (int k = 0; k < K; k++) ins2[n2++] = ins[k];
    const int rc = etr_vkn_rec_split(p, ins2, n2, (uint32_t)(ETR_CTX_TAIL0 + w));
    if (rc == 0) {
        const VkCommandBuffer cb = etr_vkn_rec_cb(p); const uint64_t rid = etr_vkn_rec_serial(p);
        etr_vkn_ops_fork(pi, pi, cb, rid); etr_vkn_state_fork(pi, pi); etr_vkn_draw_fork(pi, pi, (void *)cb, rid);
        // [cullperf 29.11] the compute cull's batches of the chunks (their passes kept them): one dispatch run at the head of the tail, outside
        // any pass, before anything reads the records (OPAQUE, a later context of the same submission)
        if (cull) etr_vkn_ncull_chunks_flush(pi, ins, (uint32_t)K, cb);
        g_last_serial[w] = rid;
        const uint64_t t1 = vkn_now_ns();
        atomic_fetch_add_explicit(&c_splits[w], 1, RLX); atomic_fetch_add_explicit(&c_chunks[w], (uint64_t)K, RLX); atomic_fetch_add_explicit(&c_surf[w], (uint64_t)n, RLX);
        atomic_fetch_add_explicit(&c_wall_ns[w], t1 - t0, RLX); atomic_fetch_add_explicit(&c_sum_ns[w], sum, RLX);
        // [5.11] the phase record; [5.18] the next split's boundaries from this one's times
        ph.valid = 1; ph.K = K; ph.t_go = t_go; ph.t_out = t1;
        if (etr_vkn_frame_cpu_t0) (void)etr_vkn_frame_cpu_t0(&ph.ep_out); else ph.ep_out = ph.ep_in;
        for (int k = 0; k < K; k++) { ph.beg[k] = g_ch[w][k].t_beg; ph.end[k] = g_ch[w][k].t_end; ph.cpu[k] = g_ch[w][k].cpu_ns; ph.core0[k] = g_ch[w][k].core0; ph.core1[k] = g_ch[w][k].core1; }
        memcpy(ph.b, bnd, sizeof(int32_t) * (size_t)(K + 1));
        // [jobs2] the uneven end over THREADS (each thread's last end; ONJOBS: each piece's): what waiting for the others costs
        if (!onj) { ph.nt = T; for (int k = 0; k < K; k++) { const int by = g_ch[w][k].by >= 0 && g_ch[w][k].by < T ? g_ch[w][k].by : 0; if (g_ch[w][k].t_end > ph.tend[by]) ph.tend[by] = g_ch[w][k].t_end; } }
        else { ph.nt = K; for (int k = 0; k < K; k++) ph.tend[k] = g_ch[w][k].t_end; }
        ph_note(w, &ph);
        if (!onj) bal_learn(w, T, nbase, t_go);
    } else {
        atomic_fetch_add_explicit(rc == -2 ? &c_lost : &c_not[w][R_SPLIT], 1, RLX);
        if (rc == -2) LOG(RED "[vkn] parrec: the split of %s lost the recording (the chunks were recorded, the context's work this frame is gone)", k_game[pi]);
    }
    atomic_store(&g_busy[w], 0);
    *out = (uint32_t)n | (uint64_t)(uint32_t)n << 32;   // the engine's own call: nothing left (start = end = n: safe for the end extension too)
    return 1;
}
uint64_t etr_vkn_parrec_range(uint8_t *job, uint8_t *arg, const uint8_t *list, uint32_t i, uint32_t w);
// The trampolines' target (host stack): the range of the loop for (job, arg, list, i); w 0 pre-pass, 1 shading.
uint64_t etr_vkn_parrec_range(uint8_t *job, uint8_t *arg, const uint8_t *list, uint32_t i, uint32_t w) {
    ETR_VKN_CALLER_SCOPE();   // [1.1b 27.11] called directly at DIRECT=1: the trampoline is the caller (as the stub made it); checks the stack is a host one
    const int32_t n = *(const int32_t *)(list + (w ? L_OP_N : L_PRE_N));
    w &= 1;
    atomic_fetch_add_explicit(&c_calls[w], 1, RLX);
    for (int k = 0; k < ETR_PR_KMAX; k++) if (job == (uint8_t *)&g_ch[w][k].job) return (uint32_t)g_ch[w][k].start | (uint64_t)(uint32_t)g_ch[w][k].end << 32;   // one of ours
    uint64_t out;
    split((int)w, job, arg, list, (int32_t)i, n, &out);
    return out;
}

// host tests: the engine functions (C stand-ins), the mode, the chunk count; the range entry is etr_vkn_parrec_range (no patch on x86)
void etr_vkn_parrec_test_set(void (*pre)(void *, void *), void (*op)(void *, void *), uint8_t *base, int mode, int k, int min) {
    g_base = base; g_fn[0] = pre; g_fn[1] = op; g_mode = mode; g_k = k; g_min = min; g_which = 3;
    if (!g_on) for (int w = 0; w < ETR_PR_SPLITS; w++) for (int j = 0; j < ETR_PR_KMAX; j++) {
        pr_chunk *c = &g_ch[w][j];
        c->idx = ETR_CTX_CHUNK0 + w * ETR_PR_KMAX + j; c->which = w;
        c->shadow = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        etr_vkn_frame_shadow(c->idx, (uint64_t)(uintptr_t)c->shadow + CB_SLOT0, (uint64_t)(uintptr_t)c->shadow + CB_SLOT1);
        pthread_mutex_init(&c->mu, NULL); pthread_cond_init(&c->cv, NULL);
        if (j > 0) { pthread_create(&c->th, NULL, worker, c); c->started = 1; }
    }
    g_on = 1;
}
void etr_vkn_parrec_test_bal(int bal) { g_bal = bal; for (int w = 0; w < ETR_PR_SPLITS; w++) g_bal_k[w] = 0; }   // [5.18] (the shares learnt again)
void etr_vkn_parrec_test_aff(int aff, int balcls) { g_aff = aff; g_balcls = balcls; }   // [5.15з]
void etr_vkn_parrec_test_steal(int steal, int n, int pct, int onjobs) { g_steal = steal; g_steal_n = n; g_steal_pct = pct; g_onjobs = onjobs; g_onjobs_ok = onjobs != 0; }   // [jobs2]
// [jobs2] pieces of the last split of pass w: K, and who recorded each (0 the engine's thread, k our worker, -1 a game worker)
int etr_vkn_parrec_test_by(int w, int *by, int cap) { int K = 0; for (int k = 0; k < ETR_PR_KMAX && k < cap; k++) by[k] = g_ch[w][k].by; pthread_mutex_lock(&g_ph_mu); K = g_ph_last[w].valid ? g_ph_last[w].K : 0; pthread_mutex_unlock(&g_ph_mu); return K; }
// [5.18] the boundaries of pass w's last split (b[0..K]); its K, 0 = none yet
int etr_vkn_parrec_bounds(int w, int32_t *b, int cap) {
    if (w < 0 || w >= ETR_PR_SPLITS) return 0;
    pthread_mutex_lock(&g_ph_mu);
    const int K = g_ph_last[w].valid ? g_ph_last[w].K : 0;
    for (int k = 0; k <= K && k < cap; k++) b[k] = g_ph_last[w].b[k];
    pthread_mutex_unlock(&g_ph_mu);
    return K;
}
void etr_vkn_parrec_test_stop(void) {
    for (int w = 0; w < ETR_PR_SPLITS; w++) for (int j = 0; j < ETR_PR_KMAX; j++) {
        pr_chunk *c = &g_ch[w][j]; if (!c->started) continue;
        pthread_mutex_lock(&c->mu); c->stop = 1; pthread_cond_broadcast(&c->cv); pthread_mutex_unlock(&c->mu); pthread_join(c->th, NULL); c->started = 0;
    }
}
void etr_vkn_parrec_stats(uint64_t out[4]) { out[0] = atomic_load(&c_splits[0]); out[1] = atomic_load(&c_splits[1]); out[2] = atomic_load(&c_chunks[0]) + atomic_load(&c_chunks[1]); out[3] = atomic_load(&c_lost); }
// ---- install ----
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? atoi(e) : d; }
static int patch(uint64_t off, const uint32_t *w, unsigned n) {
    const uintptr_t pg = (uintptr_t)getpagesize(), lo = (uintptr_t)(g_base + off) & ~(pg - 1), hi = ((uintptr_t)(g_base + off + 4 * n) + pg - 1) & ~(pg - 1);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) { LOG(RED "[vkn] parrec: mprotect RW errno %d at main+%#llx", errno, (unsigned long long)off); return -1; }
    memcpy(g_base + off, w, 4 * n);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[vkn] parrec: cannot restore RX of patched game text");
    __builtin___clear_cache((char *)(g_base + off), (char *)(g_base + off + 4 * n));
    return 0;
}
int etr_vkn_parrec_install(uint8_t *base, uint64_t size) {
    if (g_on) return 0;
    g_base = base; g_size = size;
    g_mode = env_int("DM_VK_NATIVE_PARREC", 1);
    g_k = env_int("DM_VK_NATIVE_PARREC_K", 3); if (g_k < 2) g_k = 2; if (g_k > ETR_PR_KMAX) g_k = ETR_PR_KMAX;
    g_min = env_int("DM_VK_NATIVE_PARREC_MIN", 256);
    g_which = env_int("DM_VK_NATIVE_PARREC_WHICH", 3) & 3;
    g_bal = env_int("DM_VK_NATIVE_PARREC_BAL", 1) != 0;   // [5.18 30.11]
    g_aff = env_int("DM_VK_NATIVE_PARREC_AFF", 1); if (g_aff < 0 || g_aff > 2) g_aff = 1;   // [5.15з 2.12]
    g_balcls = env_int("DM_VK_NATIVE_PARREC_BALCLS", 1) != 0;
    g_steal = env_int("DM_VK_NATIVE_PARREC_STEAL", 1); if (g_steal < 0 || g_steal > 2) g_steal = 1;   // [jobs2 3.12]
    g_steal_n = env_int("DM_VK_NATIVE_PARREC_STEAL_N", 2); if (g_steal_n < 1) g_steal_n = 1;
    g_steal_pct = env_int("DM_VK_NATIVE_PARREC_STEAL_PCT", 20); if (g_steal_pct < 5) g_steal_pct = 5; if (g_steal_pct > 60) g_steal_pct = 60;
    g_onjobs = env_int("DM_VK_NATIVE_PARREC_ONJOBS", 0); if (g_onjobs < 0 || g_onjobs > 2) g_onjobs = 0;   // [jobs2 З]
    g_ab_s = env_int("DM_VK_NATIVE_PARREC_AB", 20); if (g_ab_s < 2) g_ab_s = 20;
    if (g_mode < 0 || g_mode > 2) { LOG(RED "[vkn] DM_VK_NATIVE_PARREC=%d: not 0 / 1 / 2: 1", g_mode); g_mode = 1; }
    if (g_mode && vkn_mprof_level && vkn_mprof_level() > 0) { LOG("[vkn] parrec: off while the profiler runs (DM_VK_NATIVE_PROF > 0: its tables know the 13 contexts only)"); g_mode = 0; }
    if (!g_mode || !g_which) { LOG("[vkn] parrec (P3): DM_VK_NATIVE_PARREC=0: the pre-pass and the shading record on one thread each, as the game"); return 0; }
    if (!base || size < S_OP + 4 * N_OP || memcmp(base + S_PRE, k_orig_pre, sizeof k_orig_pre) || memcmp(base + S_OP, k_orig_op, sizeof k_orig_op)) {
        int zero = base && size >= S_OP + 4 * N_OP; for (unsigned k = 0; zero && k < 4 * N_PRE; k++) zero = !base[S_PRE + k];
        LOG("%s[vkn] parrec: the range code at main+%#x / main+%#x is not the expected build: off", zero ? "" : RED, S_PRE, S_OP); g_mode = 0; return -1;
    }
    for (int w = 0; w < ETR_PR_SPLITS; w++) for (int k = 0; k < ETR_PR_KMAX; k++) {
        pr_chunk *c = &g_ch[w][k];
        c->idx = ETR_CTX_CHUNK0 + w * ETR_PR_KMAX + k; c->which = w;
        c->shadow = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (c->shadow == MAP_FAILED) { LOG(RED "[vkn] parrec: no memory for the shadow contexts: off"); g_mode = 0; return -1; }
        etr_vkn_frame_shadow(c->idx, (uint64_t)(uintptr_t)c->shadow + CB_SLOT0, (uint64_t)(uintptr_t)c->shadow + CB_SLOT1);
        pthread_mutex_init(&c->mu, NULL); pthread_cond_init(&c->cv, NULL);
        if (k > 0 && k < g_k && (g_which & (1 << w)) && g_onjobs != 1) {   // [jobs2 З] ONJOBS=1: no threads of ours (decided below; started there if the door is shut)
            pthread_attr_t at; const int big = etr_vkn_direct_host_attr && etr_vkn_direct_host_attr(&at);   // [1.1b] own host stack at DIRECT=1
            const int e = pthread_create(&c->th, big ? &at : NULL, worker, c);
            if (big) pthread_attr_destroy(&at);
            if (e) { LOG(RED "[vkn] parrec: no worker thread: off"); g_mode = 0; return -1; }
            c->started = 1;
        }
    }
    g_fn[0] = (rb_fn)(void *)(g_base + F_PRE); g_fn[1] = (rb_fn)(void *)(g_base + F_OP);
    if (g_onjobs) {   // [jobs2 З] the door in the game's worker loop (the park patch of hle_etr_jobs2.c)
        void *hs = etr_vkn_direct_hook ? etr_vkn_direct_hook((void *)etr_vkn_parrec_help) : etr_vkn_stack_stub((void *)etr_vkn_parrec_help);
        g_onjobs_ok = hs && etr_j2_help_install && !etr_j2_help_install(hs);
        if (!g_onjobs_ok) LOG(RED "[vkn] parrec [jobs2]: DM_VK_NATIVE_PARREC_ONJOBS=%d but the game's worker loop is not patched (DM_JOB_PARK_US=off / another build): our threads", g_onjobs);
        if (g_onjobs == 1 && !g_onjobs_ok) for (int w = 0; w < ETR_PR_SPLITS; w++) for (int k = 1; k < g_k; k++) if (g_which & (1 << w)) {
            pr_chunk *c = &g_ch[w][k]; pthread_attr_t at; const int big = etr_vkn_direct_host_attr && etr_vkn_direct_host_attr(&at);
            const int e = pthread_create(&c->th, big ? &at : NULL, worker, c); if (big) pthread_attr_destroy(&at);
            if (e) { LOG(RED "[vkn] parrec: no worker thread: off"); g_mode = 0; return -1; }
            c->started = 1;
        }
    }
    // the trampolines (pre-pass, shading): keep x8 / x10 / x13 / x30, pass (job, arg, list, i, which), call the stub, back with x0 = start | end << 32
    uint32_t *t = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    void *stub = etr_vkn_direct_hook ? etr_vkn_direct_hook((void *)etr_vkn_parrec_range) : etr_vkn_stack_stub((void *)etr_vkn_parrec_range);   // [1.1b] itself at DIRECT=1
    if (t == MAP_FAILED || !stub) { LOG(RED "[vkn] parrec: no trampoline page / stub: off"); g_mode = 0; return -1; }
    static const uint32_t k_tp[12] = {0xa9be2be8, 0xa9017bed, 0xf9402be0, 0xf94037e1, 0xaa0803e2, 0x2a1b03e3, 0x52800004, 0x580000b0, 0xd63f0200, 0xa9417bed, 0xa8c22be8, 0xd65f03c0};
    static const uint32_t k_to[12] = {0xa9be2be8, 0xa9017bed, 0xf94027e0, 0xaa0d03e1, 0xf94065a2, 0x2a1303e3, 0x52800024, 0x580000b0, 0xd63f0200, 0xa9417bed, 0xa8c22be8, 0xd65f03c0};
    const uint64_t sa = (uint64_t)(uintptr_t)stub;
    memcpy(t, k_tp, sizeof k_tp); t[12] = (uint32_t)sa; t[13] = (uint32_t)(sa >> 32);
    memcpy(t + 16, k_to, sizeof k_to); t[28] = (uint32_t)sa; t[29] = (uint32_t)(sa >> 32);
    if (mprotect(t, 4096, PROT_READ | PROT_EXEC)) { LOG(RED "[vkn] parrec: trampoline mprotect errno %d: off", errno); g_mode = 0; return -1; }
    __builtin___clear_cache((char *)t, (char *)(t + 32));
    const uint64_t tp = (uint64_t)(uintptr_t)t, to = (uint64_t)(uintptr_t)(t + 16);
    const uint32_t sp[N_PRE] = {0x58000090, 0xd63f0200, 0x2a0003e9, 0x14000003, (uint32_t)tp, (uint32_t)(tp >> 32), 0xd360fc0b, 0x14000004, 0xd503201f, 0xd503201f, 0xd503201f};
    const uint32_t so[N_OP] = {0x58000070, 0xd63f0200, 0x14000003, (uint32_t)to, (uint32_t)(to >> 32), 0x2a0003e8, 0xd360fc09, 0xf94065ae, 0x5280010a, 0x72a0020a, 0x8b0a01ca,
                               0xb940014b, 0xd503201f, 0xd503201f};
    g_on = 1;
    if (((g_which & 1) && patch(S_PRE, sp, N_PRE)) || ((g_which & 2) && patch(S_OP, so, N_OP))) { g_on = 0; return -1; }
    LOG("[vkn] parrec (P3): DM_VK_NATIVE_PARREC=%d%s, %d chunks (DM_VK_NATIVE_PARREC_K), lists from %d surfaces (_MIN), %s%s: the range code of "
        "RB_Draw_3313f20 / RB_DrawModelSurfaces calls ours; chunks on shadow contexts, the recording split in order (part A, chunks, tail); [5.18] DM_VK_NATIVE_PARREC_BAL=%d (%s)",
        g_mode, g_mode == 2 ? " (check: odd frames split, even ones serial)" : "", g_k, g_min, g_which & 1 ? "pre-pass" : "", g_which == 3 ? " + shading" : g_which & 2 ? "shading" : "",
        g_bal, g_bal ? "chunk boundaries by the measured time a surface of each chunk's thread" : "equal counts of surfaces");
    LOG("[vkn] parrec [jobs2 3.12]: DM_VK_NATIVE_PARREC_STEAL=%d (%s; %d pieces more over the last %d %% of the list), DM_VK_NATIVE_PARREC_ONJOBS=%d (%s)%s",
        g_steal, !g_steal ? "a finished thread waits for the others" : g_steal == 2 ? "A/B: in even DM_VK_NATIVE_PARREC_AB periods" : "a finished thread takes the next untaken piece",
        g_k + g_steal_n > ETR_PR_KMAX - 1 ? ETR_PR_KMAX - 1 - g_k : g_steal_n, g_steal_pct, g_onjobs,
        !g_onjobs ? "our threads" : !g_onjobs_ok ? "door shut: our threads" : g_onjobs == 1 ? "the game's idle workers, no threads of ours" : "A/B: the game's workers / ours",
        g_onjobs == 2 || g_steal == 2 ? "" : "");
    pthread_once(&g_core_once, core_classes);
    LOG("[vkn] parrec [5.15з]: DM_VK_NATIVE_PARREC_AFF=%d (%s; cores mid+big mask %#x, little+mid %#x, little cores %d), DM_VK_NATIVE_PARREC_BALCLS=%d (%s)", g_aff,
        !g_aff ? "the scheduler alone" : !g_nlittle ? "no little cores here: nothing to do" : g_aff == 2 ? "shading workers on mid / big, pre-pass workers on little / mid" : "shading workers on mid / big cores",
        g_mask_fast, g_mask_slow, g_nlittle, g_balcls, g_balcls ? "time a surface per core class" : "one estimate a chunk");
    return 0;
}
void etr_vkn_parrec_census(void) {
    if (!g_on) return;
    static uint64_t pc[2], ps[2], pk[2], pn[2], pw[2], pu[2], pnot[2][R_N], pf;
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f > pf ? f - pf : 1; pf = f;
    char b[900]; int o = 0;
    static const char *const kw[2] = {"pre-pass", "shading"};
    for (int w = 0; w < 2; w++) {
        const uint64_t c = atomic_load(&c_calls[w]), s = atomic_load(&c_splits[w]), k = atomic_load(&c_chunks[w]), n = atomic_load(&c_surf[w]), wl = atomic_load(&c_wall_ns[w]), su = atomic_load(&c_sum_ns[w]);
        const uint64_t ds = s - ps[w];
        o += snprintf(b + o, sizeof b - (size_t)o, "%s%s: calls %.2f, splits %.2f a frame (chunks %.1f each, %.0f surfaces a split), chunk phase %.2f ms wall for %.2f ms of recording (x%.2f)",
                      w ? "; " : "", kw[w], (double)(c - pc[w]) / (double)df, (double)ds / (double)df, ds ? (double)(k - pk[w]) / (double)ds : 0.0, ds ? (double)(n - pn[w]) / (double)ds : 0.0,
                      ds ? (double)(wl - pw[w]) / (double)ds / 1e6 : 0.0, ds ? (double)(su - pu[w]) / (double)ds / 1e6 : 0.0, wl > pw[w] ? (double)(su - pu[w]) / (double)(wl - pw[w]) : 0.0);
        int first = 1;
        for (int r = 0; r < R_N; r++) { const uint64_t v = atomic_load(&c_not[w][r]); if (v - pnot[w][r]) { o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %llu", first ? ", not split: " : ", ", k_why[r], (unsigned long long)(v - pnot[w][r])); first = 0; } pnot[w][r] = v; }
        pc[w] = c; ps[w] = s; pk[w] = k; pn[w] = n; pw[w] = wl; pu[w] = su;
    }
    const uint64_t lost = atomic_load(&c_lost);
    LOG("%s[vkn] parrec/10s [P3]: %s; recordings lost %llu; [5.15з] AFF=%d: masks set %llu (failed %llu), a worker found on a disallowed core %llu", lost ? RED : "", b,
        (unsigned long long)lost, g_aff, (unsigned long long)atomic_load(&c_aff_set), (unsigned long long)atomic_load(&c_aff_fail), (unsigned long long)atomic_load(&c_aff_little));
    {   // [jobs2 3.12] the pieces: taken by a thread that finished first (STEAL), by the game's workers (ONJOBS)
        static uint64_t pp[2], ps[2], pe[2], ph_[2], po[2], pw[2], phc, phw;
        char q2[600]; int o2 = 0;
        for (int w = 0; w < 2; w++) {
            const uint64_t a = atomic_load(&c_pieces[w]), st = atomic_load(&c_stolen[w]), en = atomic_load(&c_stolen_eng[w]), hp = atomic_load(&c_help_pieces[w]),
                           on = atomic_load(&c_onjobs_splits[w]), wn = atomic_load(&c_wait_ns[w]);
            o2 += snprintf(q2 + o2, sizeof q2 - (size_t)o2, "%s%s: pieces %.1f a frame, taken by another thread %.2f a frame (by the engine's %.2f), by the game's workers %.2f; on-jobs splits %llu, waited for helpers %.3f ms a split",
                           w ? "; " : "", kw[w], (double)(a - pp[w]) / (double)df, (double)(st - ps[w]) / (double)df, (double)(en - pe[w]) / (double)df, (double)(hp - ph_[w]) / (double)df,
                           (unsigned long long)(on - po[w]), on > po[w] ? (double)(wn - pw[w]) / 1e6 / (double)(on - po[w]) : 0.0);
            pp[w] = a; ps[w] = st; pe[w] = en; ph_[w] = hp; po[w] = on; pw[w] = wn;
        }
        const uint64_t hc = atomic_load(&c_help_calls), hw = atomic_load(&c_help_woken);
        LOG("[vkn] parrec/10s steal [jobs2]: STEAL=%d (%s now), ONJOBS=%d (%s now): %s; game workers that helped %.2f a frame, woken for it %.2f a frame",
            g_steal, ab_on(g_steal) ? "on" : "off", g_onjobs, g_onjobs_ok && ab_on(g_onjobs) ? "on" : "off", q2, (double)(hc - phc) / (double)df, (double)(hw - phw) / (double)df);
        phc = hc; phw = hw;
    }
    // [5.11 30.11] the phase timeline of the window (run Д7), then the window starts again
    char p[2600]; int q = 0;
    pthread_mutex_lock(&g_ph_mu);
    for (int w = 0; w < ETR_PR_SPLITS; w++) {
        const ph_win *x = &PH.w[w];
        if (!x->n) { q += snprintf(p + q, sizeof p - (size_t)q, "%s%s: no split;", w ? " " : "", kw[w]); continue; }
        int top = 0; for (int t = 1; t < PH_TH; t++) if (x->eth[t] > x->eth[top]) top = t;
        q += snprintf(p + q, sizeof p - (size_t)q, "%s%s: %llu splits, in at %.2f/%.2f ms, out at %.2f/%.2f ms (wall %.2f/%.2f), engine thread #%d %s (%.0f %%), uneven end +%.2f/%.2f ms;",
                      w ? " " : "", kw[w], (unsigned long long)x->n, pav(&x->in), x->in.mx, pav(&x->out), x->out.mx, pav(&x->wall), x->wall.mx, top, g_ethn[top],
                      100.0 * (double)x->eth[top] / (double)x->n, pav(&x->spread), x->spread.mx);
        for (int k = 0; k < x->K && k < ETR_PR_KMAX; k++) {
            const double nn = (double)x->n;
            q += snprintf(p + q, sizeof p - (size_t)q, " c%d%s start +%.2f, runs %.2f/%.2f ms (on CPU %.2f), %.0f surf, cores small/mid/big %.0f/%.0f/%.0f %% (moved %.0f %%);", k,
                          k ? "" : " (engine)", pav(&x->wake[k]), pav(&x->dur[k]), x->dur[k].mx, pav(&x->oncpu[k]), pav(&x->surf[k]), 100.0 * (double)x->cls[k][0] / nn,
                          100.0 * (double)x->cls[k][1] / nn, 100.0 * (double)x->cls[k][2] / nn, 100.0 * (double)x->moved[k] / nn);
        }
        if (x->straddle || x->noframe) q += snprintf(p + q, sizeof p - (size_t)q, " crossing a frame start %llu, no frame start %llu;", (unsigned long long)x->straddle, (unsigned long long)x->noframe);
    }
    LOG("[vkn] parrec/10s phases [5.11 D7] (ms from MAIN's begin, avg/max; DM_VK_NATIVE_PARREC_BAL=%d): %s pairs %llu: shading first %.0f %%, same engine thread %.0f %%, "
        "overlap %.2f ms, gap (second in - first out) %.2f/%.2f ms", g_bal, p, (unsigned long long)PH.pairs, PH.pairs ? 100.0 * (double)PH.op_first / (double)PH.pairs : 0.0,
        PH.pairs ? 100.0 * (double)PH.same_th / (double)PH.pairs : 0.0, pav(&PH.ov), pav(&PH.gap), PH.gap.mx);
    memset(&PH, 0, sizeof PH);
    pthread_mutex_unlock(&g_ph_mu);
}
#endif
