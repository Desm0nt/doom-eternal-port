// [ETERNAL route B, ovl 27.11] The frame timeline (DM_VK_NATIVE_TIMELINE=1, default 0: a diagnostic): where the time of a frame goes on
// the CPU threads and on the GPU, ms from the frame start (the begin of MAIN, 0x33015e0), averaged and worst over 10 s:
// "[vkn] timeline/10s". Fed by hle_etr_vkn_frame.c (begin / end / queue / QueueFlush / WaitEvent / EventSignal / SyncWait / acquire /
// present), by every recording entry (etr_vkn_rec_cur: a sampled stamp of the thread and the context) and by vkn_mtf (submits, the
// presenter, GPU stamps of every submit: vkn_mtf_stamps_take). The GPU clock is put on the CPU clock by the tightest bound "a submit's GPU
// start is not before its vkQueueSubmit" (max of cpu - gpu over the window: exact when the GPU was idle at a submit).
#ifndef DM_HLE_ETR_VKN_TLINE_H
#define DM_HLE_ETR_VKN_TLINE_H
#include <stdint.h>
#include "../gfx/vkn/vkn_mtf.h"
#ifdef __cplusplus
extern "C" {
#endif

// [Р7 2.12] 24 threads (the guest waits register every guest thread that waits, not only the recording ones); the guest's own waits:
// OS = an nn::os object (hle_nativeos.c futexes: mutex / condition / semaphore / event / rw lock), KERN = a kernel wait of the SDK path
// (hle_thread.c block: lock / condition / address / WaitSynchronization), SLEEP = SleepThread (a sleep or a yield)
enum { ETR_TL_CTX = 13, ETR_TL_TH = 24 };
enum { ETR_TL_W_SYNC, ETR_TL_W_BEGIN, ETR_TL_W_PRESENT, ETR_TL_W_ACQUIRE, ETR_TL_W_FLUSH, ETR_TL_W_OS, ETR_TL_W_KERN, ETR_TL_W_SLEEP, ETR_TL_W_N };   // what a thread waited in
extern int etr_tl_on;
void etr_tl_install(int on);   // (vkn_mtf_set_tl is the caller's)
void etr_tl_begin_at(int ctx, uint64_t t_enter, uint64_t t_exit);   // ctx 0 = a new frame (t_enter)
void etr_tl_end_at(int ctx, uint64_t t);
void etr_tl_queue_at(int ctx, uint64_t serial, uint64_t t);
void etr_tl_gate_at(uint64_t t);     // END_FRAME's WaitEvent recorded
void etr_tl_signal_at(uint64_t t);   // an EventSignal
void etr_tl_wait_at(int kind, uint64_t t0, uint64_t t1);   // ETR_TL_W_* on this thread
// [Р7 2.12] a guest wait of this thread (hle_thread.c): kind ETR_TL_W_OS / _KERN / _SLEEP, sub = the object kind (OS: 1 mutex, 2 condition,
// 3 semaphore, 4 event, 5 / 6 rw read / write; KERN: 1 lock, 2 condition, 3 address, 4 sync; SLEEP: 1 sleep, 0 yield), site = the caller
// (module index + 1 in the top byte, the offset below: dm_thread_site_mod names it). Lock-free.
void etr_tl_guest_wait(int kind, int sub, uint64_t site, uint64_t t0, uint64_t t1);
void etr_tl_present_at(uint64_t serial, uint64_t t_enter, uint64_t t_ret);
void etr_tl_mtf(int ev, uint64_t a, uint64_t b, uint64_t t);   // vkn_mtf_tl_fn
void etr_tl_rec_slow(int ctx);
static inline void etr_tl_rec(int ctx) { if (__builtin_expect(etr_tl_on, 0)) etr_tl_rec_slow(ctx); }
void etr_tl_feed_stamp(const vkn_mtf_stamp *s);   // (tests; the census pulls them from vkn_mtf)
void etr_tl_census(void);   // the 10 s lines

// The window's numbers (tests; ms from the frame start unless said): avg / max over the finalised frames
typedef struct { double avg, max; uint64_t n; } etr_tl_v;
typedef struct etr_tl_sum {
    uint64_t frames;
    etr_tl_v period, rec_end, last_cmd, end_first, end_last, qflush, gate, signal, pres_enter, pres_ret, pres_block, pres_call, pres_done;
    etr_tl_v s1_cpu, s1_gb, s1_ge, s2_cpu, s2_gb, s2_ge, gpu_busy, gpu_span, gpu_idle_before, gpu_lat, overlap_next, wait_total;
    // [pres 27.11] the gated tail (submit 2: a vkQueueSubmit at the signal, or at the flush right after the head with the GPU waiting): GPU idle
    // before it (ms: CPU gate = its GPU start - the head's GPU end; GPU gate = the signal - the GPU reaching it, within the tail), the signal against
    // the head's GPU end (ms, < 0 = before the GPU needed it), the tail's submit after the signal (ms, CPU gate only)
    etr_tl_v tail_idle, sig_vs_gpu, tail_lat;
    // [Р7 2.12] the frame thread (the one that begins MAIN) between the frame's QueueFlush and the next frame's begin: the gap and its
    // waits by kind (the rest of the gap = it ran: the game's code or ours); its name
    etr_tl_v gap, gapw[ETR_TL_W_N], gap_run; char mth[16];
    int nthreads; struct { char name[16]; etr_tl_v first, last, busy, wait[ETR_TL_W_N]; } th[ETR_TL_TH];
    etr_tl_v ctx_begin[ETR_TL_CTX], ctx_last[ETR_TL_CTX], ctx_end[ETR_TL_CTX];
    double cal_ms;   // the GPU -> CPU offset bound in use (ms, for the log)
    int verdict;     // 0 no GPU data, 1 overlapped (the GPU runs during the next frame's recording), 2 serial (frame ~ recording + GPU)
} etr_tl_sum;
void etr_tl_window(etr_tl_sum *out, int reset);

#ifdef __cplusplus
}
#endif
#endif
