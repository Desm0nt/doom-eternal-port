// [7.3б 3.12] The present service (nvn_present.c): the doors the HLE present (hle_nvn.c nvnWindowAcquireTexture / nvnQueuePresentTexture
// and its timing summary) uses on the state it shares with route B. The public entries (dm_nvn_frame_mark, dm_nvn_present_feed,
// dm_nvn_pace_*, dm_frame_stats(_n), dm_frame_cpu_feed, dm_nvn_frame_count, dm_pace_cap_hz) are declared where they are called.
#pragma once
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>

#define NVN_PS_TWIN 300
extern uint64_t nvn_ps_frame;                           // the frame counter (dm_nvn_frame_count): moves on at dm_nvn_frame_mark
extern uint64_t nvn_ps_acq_wait_ns, nvn_ps_pq_wait_ns;  // pacing wait / wait for the present queue in this frame's acquires (the presenting thread resets)
extern double nvn_ps_pres_iv[NVN_PS_TWIN];              // presented intervals (ms; -1 dropped, 0 no reading), the HLE's timing summary reports them
extern unsigned nvn_ps_presn;
extern _Atomic double nvn_ps_xcpu_ms;                   // the HLE translation thread's CPU a frame (-1 none): the adaptive tier reads it
// one real-time (time-constraint) thread's declaration: period = the present period, computation = its CPU a frame (p90, DM_RT_COMP)
typedef struct { const char *who; double comp_ms, period_ms; uint64_t last; double win[120]; int n; } nvn_rt_decl;
extern nvn_rt_decl nvn_ps_rt_main;                      // the acquiring (game) thread
void nvn_ps_rt_declare(nvn_rt_decl *d, uint64_t period_ns);
void nvn_ps_rt_tick(nvn_rt_decl *d, uint64_t period_ns);
int nvn_ps_pace_adapt_enabled(void);
void nvn_ps_present_cfg(const void *win);              // win: the guest's NVNwindow (win_t)
uint64_t nvn_ps_present_period(const void *win);
void nvn_ps_trow(uint64_t f, const char *name, double v);   // a DM_NVN_TSV / [slowframe] row
int nvn_ps_frame_rec(void);
int nvn_ps_slow_on(void);
void nvn_ps_slow_emit(uint64_t f);
void nvn_ps_fstat_present(void);                       // the on-screen counter's window
void nvn_ps_gpu_feed(double gpu_ms);                   // a completed frame's GPU time
void nvn_ps_display_feed(uint64_t f, uint64_t slot, uint64_t period);
void nvn_ps_presented_feed(uint64_t f, double a_, double b_);
void nvn_ps_longframe(uint64_t f, uint64_t frame_ns, uint64_t period);
