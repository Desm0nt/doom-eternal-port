// [ETERNAL 6.7] Job worker layout (DM_JOB_THREADS) and job census (DM_JOB_CENSUS): hle_etr_jobs.c.
#pragma once
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

enum { ETR_JOBS_WORKERS = 5 };
#define ETR_JOBS_MG_OFF   0x6b2f000ull   // the job manager global (main+), queues at +0x100 + q * 8, count +0x88, worker records +0x98
#define ETR_JOBS_POOL_OFF 0xc0180ull     // the worker pool (manager+): +0 state, +0x68 / +0x90 per-worker sleep start / total ticks

typedef struct { uint64_t off; uint32_t want, put; } etr_jobs_word;
// DM_JOB_THREADS value -> the layout used (3 = Switch, 4, 5); why = a line for the log
int etr_jobs_effective(const char *env, char *why, size_t n);
// the words to change for a layout (0 for 3); out has room for 8
int etr_jobs_plan(int eff, etr_jobs_word *out);
// checks every anchor and planned word first, writes only if all match: >0 words written, 0 nothing to do, <0 a mismatch (*bad = its offset)
int etr_jobs_apply(uint8_t *base, size_t size, int eff, uint64_t *bad);

typedef struct { uint64_t state, start[ETR_JOBS_WORKERS], total[ETR_JOBS_WORKERS]; int queued[6], nworkers; uint8_t group[ETR_JOBS_WORKERS]; } etr_jobs_snap;
typedef struct {
    int init; uint64_t t0, frames0, sleep0[ETR_JOBS_WORKERS];
    uint64_t samples, exec_hist[ETR_JOBS_WORKERS + 1], sat, sat_queued, wake_late, plat_queued, parked;
} etr_jobs_census;
int etr_jobs_snap_read(etr_jobs_snap *s, const uint8_t *mg);   // 0 = the manager is not initialised yet
void etr_jobs_sample(etr_jobs_census *c, const etr_jobs_snap *s);
// the first call starts the window (returns 0); later: 1 + the line in buf when at least 10 ms of guest clock passed (less = the clock stood: no line, window kept)
int etr_jobs_line(etr_jobs_census *c, const etr_jobs_snap *s, uint64_t now, uint64_t tick_hz, uint64_t frames, int eff, char *buf, size_t n);
int etr_jobs_census_start(const uint8_t *mg, int eff, int period_us, int window_ms, uint64_t (*now_tick)(void), uint64_t (*frames)(void), _Atomic int *stop, pthread_t *out);
extern _Atomic uint64_t etr_jobs_lines;   // census lines printed so far
int dm_etr_job_threads(void);   // the layout in use (3 until patched)
