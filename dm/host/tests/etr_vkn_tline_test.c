// [ETERNAL route B, ovl 27.11] Host test of dm/host/hle_etr_vkn_tline.c (the frame timeline) alone, on fake clocks (each thread its own),
// x86 Linux (WSL gcc). Two synthetic frame models, 20 frames each, three recording threads + the engine thread:
//   serial    recording 0.5..19 ms, QueueFlush 19.4, GPU 19.4..46.4 (27 ms), the present blocked until the GPU is done, next frame at 46.6:
//             expect period 46.6, GPU busy 27, overlap with the next frame's recording ~0, verdict "serial", present blocked ~27;
//   overlap   (the audit's model) recording 0.5..35, GPU 35..62, the present returns at once, next frame at 40: overlap ~21.5, verdict
//             "overlap", period 40;
//   off       DM_VK_NATIVE_TIMELINE=0: every hook does nothing.
// The GPU clock runs 1 s behind the CPU clock (the offset bound must find it). Plain, ASan and TSan (etr_vkn_test.sh).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "../hle_etr_vkn_tline.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define NEAR(a, b, tol) do { const double a_ = (a), b_ = (b); g_checks++; if (fabs(a_ - b_) > (tol)) { g_fails++; printf("FAIL %s:%d: %s = %.3f, want %.3f +- %.3f\n", __FILE__, __LINE__, #a, a_, b_, (double)(tol)); } } while (0)

static __thread uint64_t t_now;   // each thread's fake clock (ns)
uint64_t vkn_now_ns(void) { return t_now; }
static const uint64_t MS = 1000000ull, GPU_BEHIND = 1000000000ull;

typedef struct { double rec_end, flush, gpu_ms, pres_ret, period, gpu_start; } model;
static model g_m; static uint64_t g_t0; static pthread_barrier_t g_bar; static _Atomic int g_stop;
static void *rec_thread(void *a) {
    const int k = (int)(intptr_t)a;
    for (;;) {
        pthread_barrier_wait(&g_bar);
        if (atomic_load(&g_stop)) break;
        const uint64_t t0 = g_t0, end = t0 + (uint64_t)(g_m.rec_end * MS);
        const int ctx = k == 0 ? 5 : k == 1 ? 7 : 4;   // DEPTH_OCCLUSION, OPAQUE, shadows
        for (t_now = t0 + MS / 2; t_now <= end; t_now += 10000) etr_tl_rec_slow(ctx);   // a recording call every 10 us
        pthread_barrier_wait(&g_bar);
    }
    return NULL;
}
static uint64_t g_serial; static int g_gapw;
static void run_frame(void) {
    const uint64_t t0 = g_t0;
    t_now = t0;
    for (int c = 0; c < ETR_TL_CTX; c++) etr_tl_begin_at(c, t0 + (uint64_t)c * 1000, t0 + (uint64_t)c * 1000 + 500);
    pthread_barrier_wait(&g_bar);   // the recording threads go
    pthread_barrier_wait(&g_bar);   // ... and are done
    const uint64_t te = t0 + (uint64_t)((g_m.rec_end + 0.2) * MS);
    etr_tl_gate_at(te - 100000);
    uint64_t ser[ETR_TL_CTX];
    for (int c = 0; c < ETR_TL_CTX; c++) { etr_tl_end_at(c, te); ser[c] = ++g_serial; etr_tl_queue_at(c, ser[c], te + 1000); }
    const uint64_t tf = t0 + (uint64_t)(g_m.flush * MS);
    etr_tl_wait_at(ETR_TL_W_FLUSH, tf, tf + 50000);
    etr_tl_mtf(VKN_MTF_TL_SUBMIT, ser[11], 12, tf);
    etr_tl_signal_at(tf + 100000);
    etr_tl_mtf(VKN_MTF_TL_SUBMIT, ser[12], 1, tf + 100000);
    etr_tl_mtf(VKN_MTF_TL_PRESENT_CALL, ser[12], 0, tf + 150000);
    etr_tl_mtf(VKN_MTF_TL_PRESENT_DONE, ser[12], 0, tf + 400000);
    etr_tl_present_at(ser[12], tf + 120000, t0 + (uint64_t)(g_m.pres_ret * MS));
    // the GPU: submit 1 runs gpu_ms - 0.3, submit 2 0.3 right after it (on the GPU's clock, 1 s behind)
    const uint64_t gb = t0 + (uint64_t)(g_m.gpu_start * MS) - GPU_BEHIND, ge1 = gb + (uint64_t)((g_m.gpu_ms - 0.3) * MS);
    const vkn_mtf_stamp s1 = {ser[11], tf, gb, ge1, 12, 0}, s2 = {ser[12], tf + 100000, ge1, ge1 + 300000, 1, 1};
    etr_tl_feed_stamp(&s1); etr_tl_feed_stamp(&s2);
    if (g_gapw) {   // [Р7] the frame thread after its flush: an nn::os event 12..15, a SyncWait 15..16, a sleep 16..16.5 (ms from the frame start)
        etr_tl_guest_wait(ETR_TL_W_OS, 4, 1ull << 56 | 0x1234, t0 + 12 * MS, t0 + 15 * MS);
        etr_tl_wait_at(ETR_TL_W_SYNC, t0 + 15 * MS, t0 + 16 * MS);
        etr_tl_guest_wait(ETR_TL_W_SLEEP, 1, 2ull << 56 | 0x88, t0 + 16 * MS, t0 + 16 * MS + MS / 2);
    }
    g_t0 += (uint64_t)(g_m.period * MS);
}
static void run(const model *m, int frames) { g_m = *m; for (int f = 0; f < frames; f++) run_frame(); }

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    // off: nothing is kept
    etr_tl_install(0);
    t_now = 5 * MS; etr_tl_begin_at(0, 5 * MS, 5 * MS); etr_tl_rec(0); etr_tl_present_at(1, 6 * MS, 7 * MS);
    etr_tl_sum s; etr_tl_window(&s, 1); CHECK(s.frames == 0);
    etr_tl_install(1);
    pthread_barrier_init(&g_bar, NULL, 4);
    pthread_t th[3]; for (int i = 0; i < 3; i++) pthread_create(&th[i], NULL, rec_thread, (void *)(intptr_t)i);
    g_t0 = 100 * MS;
    // serial
    const model ser = {19.0, 19.4, 27.0, 46.5, 46.6, 19.4};
    run(&ser, 20);
    etr_tl_window(&s, 1);
    printf("serial: frames %llu period %.2f rec_end %.2f gpu busy %.2f span %.2f s1 gpu %.2f..%.2f overlap %.2f present blocked %.2f verdict %d threads %d\n",
           (unsigned long long)s.frames, s.period.avg, s.rec_end.avg, s.gpu_busy.avg, s.gpu_span.avg, s.s1_gb.avg, s.s1_ge.avg, s.overlap_next.avg, s.pres_block.avg, s.verdict, s.nthreads);
    CHECK(s.frames >= 16);
    NEAR(s.period.avg, 46.6, 0.01); NEAR(s.rec_end.avg, 19.0, 0.05); NEAR(s.gpu_busy.avg, 27.0, 0.01); NEAR(s.s1_gb.avg, 19.4, 0.01);
    NEAR(s.overlap_next.avg, 0.0, 0.01); NEAR(s.pres_block.avg, 46.5 - 19.52, 0.01); NEAR(s.qflush.avg, 19.4, 0.01); NEAR(s.signal.avg, 19.5, 0.01);
    NEAR(s.gpu_idle_before.avg, 46.6 - 27.0, 0.02); NEAR(s.gpu_lat.avg, 0.0, 0.01); NEAR(s.pres_call.avg, 19.55, 0.01);
    CHECK(s.verdict == 2); CHECK(s.nthreads == 4);
    int rec_threads = 0;
    for (int t = 0; t < s.nthreads; t++) if (s.th[t].busy.n) { rec_threads++; NEAR(s.th[t].busy.avg, 18.5, 0.2); NEAR(s.th[t].first.avg, 0.5, 0.1); }
    CHECK(rec_threads == 3);
    NEAR(s.ctx_last[7].avg, 19.0, 0.1); NEAR(s.ctx_end[12].avg, 19.2, 0.01); NEAR(s.ctx_begin[12].avg, 0.012, 0.001);
    CHECK(s.th[0].wait[ETR_TL_W_PRESENT].n > 0 || s.th[3].wait[ETR_TL_W_PRESENT].n > 0);
    // the audit's model: overlapped
    const model ovl = {35.0, 35.4, 27.0, 35.6, 40.0, 35.4};
    run(&ovl, 4); etr_tl_window(&s, 1);   // (the frames finalised here straddle the two models)
    run(&ovl, 20);
    etr_tl_window(&s, 1);
    printf("overlap: frames %llu period %.2f rec_end %.2f gpu busy %.2f overlap %.2f present blocked %.2f verdict %d\n",
           (unsigned long long)s.frames, s.period.avg, s.rec_end.avg, s.gpu_busy.avg, s.overlap_next.avg, s.pres_block.avg, s.verdict);
    NEAR(s.period.avg, 40.0, 0.01); NEAR(s.rec_end.avg, 35.0, 0.05); NEAR(s.overlap_next.avg, 35.4 + 27.0 - 40.0, 0.05); CHECK(s.verdict == 1);
    NEAR(s.gpu_idle_before.avg, 40.0 - 27.0, 0.02);
    // [Р7 2.12] the gap of the frame thread: flush 10.4, next frame 20: 9.6 ms, of it nn::os 3, SyncWait 1, sleep 0.5, the present 0.08
    const model gp = {10.0, 10.4, 8.0, 10.6, 20.0, 10.4};
    g_gapw = 1; run(&gp, 4); etr_tl_window(&s, 1);
    run(&gp, 20);
    etr_tl_window(&s, 0);
    printf("gap: frames %llu gap %.2f os %.2f sync %.2f sleep %.2f present %.2f run %.2f thread %s\n", (unsigned long long)s.frames, s.gap.avg, s.gapw[ETR_TL_W_OS].avg,
           s.gapw[ETR_TL_W_SYNC].avg, s.gapw[ETR_TL_W_SLEEP].avg, s.gapw[ETR_TL_W_PRESENT].avg, s.gap_run.avg, s.mth);
    CHECK(s.gap.n >= 16); NEAR(s.gap.avg, 9.6, 0.01); NEAR(s.gapw[ETR_TL_W_OS].avg, 3.0, 0.01); NEAR(s.gapw[ETR_TL_W_SYNC].avg, 1.0, 0.01);
    NEAR(s.gapw[ETR_TL_W_SLEEP].avg, 0.5, 0.01); NEAR(s.gapw[ETR_TL_W_PRESENT].avg, 10.6 - 10.52, 0.01); NEAR(s.gap_run.avg, 9.6 - 4.58, 0.02);
    CHECK(s.mth[0] != 0);
    g_gapw = 0;
    etr_tl_census();   // (prints the lines: the gap, the guest waits by site, the threads)
    atomic_store(&g_stop, 1); pthread_barrier_wait(&g_bar);
    for (int i = 0; i < 3; i++) pthread_join(th[i], NULL);
    if (g_fails) { printf("etr_vkn_tline_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_tline_test: %d checks passed\n", g_checks);
    return 0;
}
