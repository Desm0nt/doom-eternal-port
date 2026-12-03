// [6.1 3.12] The gate census (DM_SVC_CENSUS=1, default 0: a diagnostic): how often guest threads go through the gate (SVCs by number,
// cntpct / cntvct reads), how long the SVCs take, and what the DM_NATIVE_OS primitives do a frame (locks, waits, futex sleeps, wakes
// that found nothing to take). hle_svc_census.c prints it every 10 s with the frame count of [vkn] frame/10s ("[os] gate/10s [6.1]",
// "[os] nativeos/10s [6.1]"); hle_thread.c adds the scheduler lock G ("[os] G/10s [6.1]"). Off: one relaxed load and a branch per
// counted event. On: relaxed adds into one of 16 shards picked by a hash of pthread_self (no TLS, no allocation, few shared lines).
// The storage is weak in every file that includes this header (one copy after the link): a test that links hle_svc.c or hle.c alone
// (etr_alias_keep_test, t_loader_weak) needs nothing more.
#ifndef DM_HLE_SVC_CENSUS_H
#define DM_HLE_SVC_CENSUS_H
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>

enum {
    SC_GATE_CNTPCT, SC_GATE_CNTVCT, SC_YIELD,                       // gate reads of the counters; SleepThread 0 / -1 / -2 (a yield)
    SC_LOCK, SC_LOCK_SLOW, SC_LOCK_SLEEP,                           // critical sections: entered, missed the first try, futex sleeps
    SC_CV_WAIT, SC_CV_SIGNAL, SC_CV_BCAST,                          // the game's condition variables (on its MutexType)
    SC_SEM_ACQ, SC_SEM_SLEEP, SC_SEM_SPURIOUS, SC_SEM_REL, SC_SEM_WAKE, SC_SEM_REL_NOWAIT,   // semaphores: acquires (+ try / timed), sleeps,
                                                                    // wakes that found the count 0, releases, threads asked to wake, releases with no waiter
    SC_EV_SIG, SC_EV_WAIT, SC_EV_SLEEP, SC_EV_SPURIOUS,             // events: signals, waits (+ try / timed), sleeps, wakes that found it clear
    SC_RW, SC_RW_SLEEP,                                             // reader-writer locks: acquires, sleeps
    SC_OPS_RING,                                                    // op ring entries (DM_NATIVE_OS_LOG)
    SC_N
};
typedef struct { _Alignas(64) _Atomic uint64_t svc_n[256], svc_ns[256], k[SC_N], svcd_n[128], svcd_ns[128]; } dm_sc_shard;   // [6.2] svcd: the SVCs that went direct (DM_NATIVE_SVC)
__attribute__((weak)) _Atomic int dm_sc_on = -1;   // -1 not read yet, 0 off, 1 on (DM_SVC_CENSUS)
__attribute__((weak)) dm_sc_shard dm_sc[16];
static inline int dm_sc_enabled(void) {
    int v = atomic_load_explicit(&dm_sc_on, memory_order_relaxed);
    if (__builtin_expect(v >= 0, 1)) return v;
    const char *e = getenv("DM_SVC_CENSUS"); v = e && *e && *e != '0';
    atomic_store_explicit(&dm_sc_on, v, memory_order_relaxed);
    return v;
}
static inline dm_sc_shard *dm_sc_me(void) { const uint64_t x = (uint64_t)(uintptr_t)pthread_self(); return &dm_sc[(x * 0x9E3779B97F4A7C15ull) >> 60]; }
static inline void dm_sc_add(int k, uint64_t v) { if (dm_sc_enabled()) atomic_fetch_add_explicit(&dm_sc_me()->k[k], v, memory_order_relaxed); }
static inline void dm_sc_svc(int num, uint64_t ns) {
    if (num < 0 || num > 255) return;
    dm_sc_shard *s = dm_sc_me();
    atomic_fetch_add_explicit(&s->svc_n[num], 1, memory_order_relaxed); atomic_fetch_add_explicit(&s->svc_ns[num], ns, memory_order_relaxed);
}
// [6.2 3.12] DM_NATIVE_SVC: an SVC that went to its host function without the gate (hle_nsvc.c dm_svc_direct), by number and by caller
static inline void dm_sc_svcd(int num, uint64_t ns) {
    if (num < 0 || num > 127) return;
    dm_sc_shard *s = dm_sc_me();
    atomic_fetch_add_explicit(&s->svcd_n[num], 1, memory_order_relaxed); atomic_fetch_add_explicit(&s->svcd_ns[num], ns, memory_order_relaxed);
}
void dm_sc_svcd_caller(int num, uint64_t lr);   // hle_svc_census.c: a small table (SVC number, the wrapper's return address) -> count
const char *dm_sc_svc_name(int num);            // hle_svc_census.c
// hle_svc_census.c: the 10 s lines (hle_etr_vkn_frame.c calls it with the frames of the window)
void dm_svc_census(uint64_t frames);
// hle_thread.c: the scheduler lock's window (acquisitions, contended ones and their wait, hold time, by source line) and the
// nn::os sleep bookkeeping (with / without G); prints its own line, resets the window
void dm_thread_g_census(double frames);
#endif
