// [jobs2 3.12] The game's job system, measured and tuned from the worker loop: hle_etr_jobs2.c (study docs/JOBS_STUDY_2026-12-03.md).
//   DM_JOB_PARK_US   spin before a worker sleeps (us; unset = the game's own jobs_parkAfterUs, 50); live, A/B: DM_JOB_PARK_AB=<s>
//   with DM_ETR_JOBPROF=1 (dup's job census): the chain of jobs before the recording, a frame (needs DM_JOBTRACE=1), "[jobs] chain/10s"
//   DM_JOB_PRIO_LIST priorities of listed job functions at their creation (main+0x2d17200): "0x123456[:p],..." (empty = off); A/B: DM_JOB_PRIO_AB=<s>
// Pure parts (instruction words, parsing, the census on a list of trace events) are host-tested: dm/host/tests/etr_jobs2_test.c.
#pragma once
#include <stddef.h>
#include <stdint.h>

// ---- the worker loop patch (main+0x2d1be78) ----
enum {
    ETR_J2_PARK_SITE = 0x2d1c060,   // cbz x23 / add x8, x23, x21 / cmp x0, x8 / b.ge sleep: the spin limit of an idle worker
    ETR_J2_PARK_BACK = 0x2d1c070, ETR_J2_PARK_START = 0x2d1c124, ETR_J2_PARK_SLEEP = 0x2d1c12c,
    ETR_J2_SLEEP_SITE = 0x2d1c17c,  // after AcquireSemaphore of the sleep: add x8, x8, x9 / str x8, [x10] / str xzr, [x22] / b 0x2d1c070
    ETR_J2_PRIO_SITE = 0x2d17200,   // job creation from a declaration {fn, arg, ...} with a priority (w2): its 4 prologue words
    ETR_J2_PRIO_BACK = 0x2d17210,
    ETR_J2_WRAP = 0x2d173b0,        // the record function of such jobs: calls decl.fn(decl.arg) (the record's +0x20 holds the copy)
    ETR_J2_PREPASS_JOB = 0x326c610, // the pre-pass recording job (RB_Draw_3313f20's parallel loop): the end of the chain the census follows
    ETR_J2_PRIO_MAX = 8, ETR_J2_TRAMP_WORDS = 40,
};
extern const uint32_t etr_j2_park_words[4], etr_j2_sleep_words[4], etr_j2_prio_words[4], etr_j2_wrap_words[4];
// the cell the park trampoline reads every spin step (host memory; 64-byte line): limit in ticks (< 0 = the game's own, x21), help flag
typedef struct { int64_t limit; uint32_t help, respin; uint64_t help_fn, pad[5]; } etr_j2_cell;   // respin (+12): a woken worker spins a new window   // help_fn at +16 (the trampoline reads it there)
typedef struct { uint32_t n, pad; uint64_t fn[ETR_J2_PRIO_MAX]; uint64_t prio[ETR_J2_PRIO_MAX]; uint64_t hits; } etr_j2_prio_tab;
// the trampolines (absolute addresses; t = where they will run): words written, 0 = no room
int etr_j2_park_tramp(uint32_t *t, int cap, uint64_t main_base, uint64_t cell, uint64_t help_fn);
int etr_j2_sleep_tramp(uint32_t *t, int cap, uint64_t main_base, uint64_t counters, uint64_t cell);   // counters: 8 lines of 64 bytes, [worker index & 7]
int etr_j2_prio_tramp(uint32_t *t, int cap, uint64_t main_base, uint64_t tab, int lse);   // [relmods 3.12] lse 0: the hit count without stadd (ARMv8.0 cores, APP-04)
int etr_j2_inner_tramp(uint32_t *t, int cap, uint64_t main_base, uint64_t ring);   // the wrapper's entry: event 14 Inner {sem = decl.fn} into the ring (ring = its index word)
void etr_j2_absjump(uint32_t *w, uint64_t target);   // the 4 words at a site: ldr x16, #8; br x16; .quad target
int64_t etr_j2_us_ticks(int64_t us);                  // 19.2 MHz (the guest's system tick)
// "0x2d1a000[:p],main+0x123,..." -> main offsets and priorities (default 0); entries written
int etr_j2_parse_list(const char *s, uint64_t *off, uint64_t *prio, int cap);
int etr_j2_ab_phase(int64_t ab_s, uint64_t mono_s);   // 1 = the new value's half (as DM_HLE_SPIN_AB: seconds / N even), ab_s <= 0: 1

// ---- the chain census of the trace ring (with DM_ETR_JOBPROF) ----
typedef struct { uint64_t sem, tp, lr, arg, tick, fn, x19, x24; } etr_jt_ev;   // hle_svc.c's ring entry
enum { ETR_JT_ACQ = 0, ETR_JT_REL = 3, ETR_JT_PUSH = 4, ETR_JT_POP = 5, ETR_JT_RUN = 6, ETR_JT_RUNPAR = 7, ETR_JT_RUNEND = 9, ETR_JT_DONE = 10 };
enum { ETR_J2_FN_TOP = 64, ETR_J2_THR = 32, ETR_J2_CHAIN = 24, ETR_J2_REC = 1 << 18 };
typedef struct { uint64_t fn, n, ticks, chain_n, chain_exec, chain_queue, push_prio[6]; } etr_j2_fnrow;
typedef struct etr_j2_prof {
    uint64_t main_base, wrap;            // absolute main, the wrapper's address
    // per record index (value & 0x3ffff): the job's function, its run, who pushed it (the pusher's last run record) and when
    struct { uint64_t fn, run, end, push, pusher, popped; uint32_t pusher_idx; uint8_t prio, woke; } *rec;
    struct { uint64_t tp, last_idx, last_tick; int acq; } th[ETR_J2_THR];
    uint64_t events, runs, frames, lost_fn;
    uint64_t qwait[6][2], qwait_n[6][2];   // push -> pop by priority: [0] the popper was awake, [1] it had just woken
    etr_j2_fnrow fns[ETR_J2_FN_TOP]; uint64_t fns_over;
    uint64_t chain_ticks, chain_links, chain_n, chain_exec, chain_queue, chain_cut;
} etr_j2_prof;
int etr_j2_prof_init(etr_j2_prof *p, uint64_t main_base);   // 0 = ok (allocates the record table)
void etr_j2_prof_free(etr_j2_prof *p);
void etr_j2_prof_feed(etr_j2_prof *p, const etr_jt_ev *e);
// the window's line (and the reset of its sums); hz = the ring's tick rate
int etr_j2_prof_line(etr_j2_prof *p, uint64_t hz, char *buf, size_t n);

// ---- the host side (the phone) ----
struct etr_j2_module;
int etr_j2_park_live_us(void);          // the spin limit in force now (us; -1 = the game's own)
uint64_t etr_j2_sleeps(int worker);     // sleeps so far of worker i (the counter of the patched loop)
// [jobs2 З] the recording pieces on the game's idle workers (hle_etr_vkn_parrec.c, DM_VK_NATIVE_PARREC_ONJOBS): the function an idle
// group-0 worker calls from its spin while the flag is up (installed only with the park patch), the flag, the wake of n sleepers
int etr_j2_help_install(void *fn);      // 0 = installed (the park patch is in), -1 = not available
void etr_j2_help_flag(int on);
int etr_j2_wake(int n);                 // sleepers of group 0 woken (the engine's own wake: the pool's count down, the group semaphore up)
