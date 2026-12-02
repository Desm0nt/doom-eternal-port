// [ETERNAL] Native nn::os synchronization for DOOM Eternal's main module (DM_NATIVE_OS, default 1 = on since 6.1 3.12; every run env
// had DM_NATIVE_OS=1 since fast36, only the code's default lagged; =0 = the SDK path below).
// Off: main's nn::os calls go to the SDK, which runs its user-mode protocol (InternalCriticalSection / InternalConditionVariable)
// over the emulated Horizon kernel (hle_thread.c: ArbitrateLock / WaitProcessWideKeyAtomic under the global lock G).
// On: the loader binds main's GOT entries of the families below to the host functions here (loader.c relocate(), main only; the
// SDK's own references keep the SDK). The SDK logic of each function (sdk.raw, SDK 12.3.1) is kept as it is, only its two
// primitives run on Linux futexes on the object's own 32-bit words: no kernel emulation, no G on the fast or the wake path.
//   DM_NATIVE_OS=1 / unset (or "all"): every family; 0: none; or a comma list of: mutex (MutexType + ConditionVariableType, which
//   waits on a MutexType), sem (SemaphoreType), event (EventType), rw (ReaderWriterLockType). DM_NATIVE_OS_SPIN=<n> (default 64): polls
//   of a held lock before sleeping. DM_NATIVE_OS_LOG=0: no op ring (semaphore / event / condition variable ops, printed by the hang dump).
//   [6.1 3.12] DM_NATIVE_OS_FAST=1 (default; 0 = the 2.12 behaviour): hle_thread.c's sleep bookkeeping (dm_nos_wait_begin / _end)
//   takes no G (it took G twice a futex sleep). DM_NATIVE_OS_WAKE=1 (an A/B for the phone; default 0 = the SDK's Broadcast inside the
//   critical section): a semaphore release wakes as many sleepers as it released units (at most the waiters it counts in the
//   SemaphoreType's padding word +0x24) instead of all of them, and a release / an event signal wakes after leaving the object's
//   critical section. Exact (every waiter re-checks its predicate under the critical section, a wake is only a hint), but not proven
//   faster: on the PC host (t_nativeos NOS_BENCH=1, 3 workers, medians of 7) the round is 6-21 % shorter for 1-12 units of 5-100 us
//   and 50 % longer for 24 units of 2 us released one at a time, and the herd stress sleeps 6x more often (the SDK's Broadcast keeps
//   the workers awake between quick pushes, as on the Switch); so it stays off until a run shows it is not slower.
// A family is replaced all or nothing (main imports every function of each family it uses), so one object never sees both
// protocols. Not replaced (stay on the SDK + emulated kernel): threads, sleeps / yields, TLS, SystemEvent (kernel handles),
// everything that returns or waits on handles. main imports no MultiWait / LightEvent / Barrier / MessageQueue / TimerEvent and
// no other SDK function that takes one of these object types, so main's objects never reach SDK-internal code; the SDK's own
// objects (and the host HLE code calling SDK functions through guest_sym: hle_guestthread.c, hle_audren.c) keep the SDK protocol.
//
// Primitives (word semantics chosen to read like Horizon's in a hang dump):
//   critical section word: 0 free, else owner tag (the guest thread handle, ThreadType+0x1b0; 1 if none) | 0x40000000 when a
//     thread may sleep on it (futex). Barging, no hand-off; a woken waiter takes it with the waiter bit set (Drepper's mutex 2).
//   condition word: bit 0 = a waiter registered (set while the waiter still holds the critical section), bits 1.. = sequence.
//     Signal: sequence + 2, futex wake 1; Broadcast: sequence + 2 and bit 0 cleared, wake all; nothing when no waiter. A waiter
//     between registering and sleeping returns at once (spurious wake: every SDK loop and the game's re-check the predicate).
//   Futex waiters wake in arrival order (CFS threads share one futex priority), not by guest priority as Horizon does.
// A thread that sleeps here is in a native wait for hle_thread.c (dm_nos_wait_begin / _end): it gives its emulated core up
// (DM_CORE_SCHED core token or DM_VCORE running count) as block() does, a DOOM same-core handoff does not wait for it, and the
// hang dump prints the object, its state and the op ring entries for it.
#ifndef DM_NATIVEOS_TEST
#include "dm.h"
#include "hle.h"
#endif
#include "hle_svc_census.h"   // [6.1 3.12] DM_SVC_CENSUS
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

void *dm_nativeos_lookup(const char *name);
void dm_nativeos_report(void);
void dm_nativeos_dump(const uint64_t *objs, const uint32_t *tids, int n);

#if defined(__linux__)
#include <errno.h>
#include <limits.h>
#include <time.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <linux/futex.h>

extern pthread_key_t g_keytlr;                 // loader.c: the guest's tpidrro_el0 (ThreadLocalRegion)
void *dm_nos_wait_begin(int kind, uint64_t obj, uint64_t lr);   // hle_thread.c
void dm_nos_wait_end(void *tok);
int dm_detclock_enabled(void);
uint64_t guest_ns(void);

enum { NW_MUTEX = 1, NW_CV, NW_SEM, NW_EVENT, NW_RW_READ, NW_RW_WRITE };   // dm_nos_wait_begin kinds (hle_thread.c names them)
#define NOS_W 0x40000000u
#define TLR_CUR_THREAD 0x1f8   // ThreadLocalRegion: current ThreadType* (sdk LockMutex: mrs tpidrro_el0; ldr x20, [x8, #0x1f8])
#define THR_HANDLE 0x1b0       // ThreadType: thread handle (sdk InternalConditionVariableImplByHorizon::Wait compares the lock tag)

static int g_spin = 64;
static int g_fast = 1;         // [6.1 3.12] DM_NATIVE_OS_FAST: the sleep bookkeeping without G (hle_thread.c reads it; here for the report line)
static int g_wake = 0;         // [6.1 3.12] DM_NATIVE_OS_WAKE (read with DM_NATIVE_OS, before main runs; default 0 until the phone's A/B)
static unsigned g_fam;         // FAM_* bits bound in main
enum { FAM_MUTEX = 1, FAM_SEM = 2, FAM_EVENT = 4, FAM_RW = 8 };

// ---------- current guest thread ----------
static inline uint8_t *cur_thread(void) {
    uint8_t *tlr = pthread_getspecific(g_keytlr);
    return tlr ? *(uint8_t *volatile *)(tlr + TLR_CUR_THREAD) : NULL;
}
static inline uint32_t thr_tag(const uint8_t *t) {
    uint32_t h = t ? *(const volatile uint32_t *)(t + THR_HANDLE) : 0;
    return h && h < NOS_W ? h : 1;
}

// ---------- op ring (DM_NATIVE_OS_LOG, default on) ----------
enum { OP_SEM_ACQ = 1, OP_SEM_TRY, OP_SEM_TIMED, OP_SEM_REL, OP_EV_SIG, OP_EV_CLR, OP_EV_WAIT, OP_EV_TRY, OP_EV_TIMED,
       OP_CV_WAIT, OP_CV_SIG, OP_CV_BC, OP_SLEEP, OP_WOKE, OP_INIT_SEM, OP_INIT_EV };
static const char *const g_opname[] = {"?", "sem-acquire", "sem-try", "sem-timed", "sem-release", "ev-signal", "ev-clear", "ev-wait",
    "ev-try", "ev-timed", "cv-wait", "cv-signal", "cv-broadcast", "sleep", "woke", "sem-init", "ev-init"};
typedef struct { uint64_t tick, obj, lr; uint32_t tid; int16_t op, v; uint32_t seq, pad; } nos_ev_t;   // [6.1] seq: the low bits of the slot's index (a
// slot claimed but not written yet still holds the op of 2^18 ops before: a reader skips it)
#define NOS_RING (1u << 18)
static nos_ev_t g_ring[NOS_RING]; static _Atomic uint64_t g_ring_n; static int g_log_on = 1;
static inline uint64_t nos_tick(void) {
#if defined(__aarch64__)
    uint64_t v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); return v;
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}
static void nos_log(int op, const void *obj, int v, uint32_t tid, uint64_t lr) {
    if (!g_log_on) return;
    dm_sc_add(SC_OPS_RING, 1);
    const uint64_t k = atomic_fetch_add_explicit(&g_ring_n, 1, memory_order_relaxed);
    nos_ev_t *e = &g_ring[k & (NOS_RING - 1)];
#define RST(f, x) __atomic_store_n(&e->f, (x), __ATOMIC_RELAXED)   // [6.1] relaxed: sem_revert_check reads the ring while others write it
    RST(tick, nos_tick()); RST(obj, (uint64_t)(uintptr_t)obj); RST(lr, lr); RST(tid, tid); RST(op, (int16_t)op); RST(v, (int16_t)v); RST(seq, (uint32_t)k);
#undef RST
}
static _Atomic uint64_t g_n_sleep[8], g_n_selflock;

// ---------- futex + deadlines ----------
typedef struct { int inf, det; struct timespec abs; uint64_t guest_dl; } nos_dl_t;
static void dl_make(nos_dl_t *d, int64_t ns) {   // ns < 0 never happens here (callers handle <= 0 as "try once")
    d->inf = 0; d->det = dm_detclock_enabled();
    if (d->det) { d->guest_dl = guest_ns() + (uint64_t)ns; return; }
    clock_gettime(CLOCK_MONOTONIC, &d->abs);
    if (ns > (int64_t)100 * 365 * 86400 * 1000000000ll) { d->inf = 1; return; }
    d->abs.tv_sec += (time_t)(ns / 1000000000); d->abs.tv_nsec += (long)(ns % 1000000000);
    if (d->abs.tv_nsec >= 1000000000) { d->abs.tv_sec++; d->abs.tv_nsec -= 1000000000; }
}
static int dl_expired(const nos_dl_t *d) {
    if (d->inf) return 0;
    if (d->det) return guest_ns() >= d->guest_dl;
    struct timespec n; clock_gettime(CLOCK_MONOTONIC, &n);
    return n.tv_sec > d->abs.tv_sec || (n.tv_sec == d->abs.tv_sec && n.tv_nsec >= d->abs.tv_nsec);
}
// Sleep while *a == v. Returns 1 on timeout, 0 otherwise (woken, value changed, signal: callers re-check)
static int fx_wait(_Atomic uint32_t *a, uint32_t v, const nos_dl_t *d) {
    long r;
    if (!d || d->inf) r = syscall(SYS_futex, (uint32_t *)a, FUTEX_WAIT_PRIVATE, v, NULL, NULL, 0);
    else if (d->det) {   // deterministic guest clock: poll it every ms (hle_thread.c's waits re-check it when the clock advances)
        if (dl_expired(d)) return 1;
        struct timespec rel = {0, 1000000};
        r = syscall(SYS_futex, (uint32_t *)a, FUTEX_WAIT_PRIVATE, v, &rel, NULL, 0);
        if (r && errno == ETIMEDOUT) return dl_expired(d);
    } else r = syscall(SYS_futex, (uint32_t *)a, FUTEX_WAIT_BITSET_PRIVATE, v, &d->abs, NULL, FUTEX_BITSET_MATCH_ANY);
    return r && errno == ETIMEDOUT;
}
static inline void fx_wake(_Atomic uint32_t *a, int n) { syscall(SYS_futex, (uint32_t *)a, FUTEX_WAKE_PRIVATE, n, NULL, NULL, 0); }

// ---------- critical section (SDK InternalCriticalSection) ----------
static inline int cs_try(_Atomic uint32_t *w, uint32_t tag) { uint32_t z = 0; return atomic_compare_exchange_strong(w, &z, tag); }
static void cs_enter_slow(_Atomic uint32_t *w, uint32_t tag, int kind, uint64_t obj, uint64_t lr) {
    dm_sc_add(SC_LOCK_SLOW, 1);
    for (int i = 0; i < g_spin; i++) {
        if (!atomic_load_explicit(w, memory_order_relaxed) && cs_try(w, tag)) return;
#if defined(__aarch64__)
        __asm__ volatile("yield");
#endif
    }
    void *tok = NULL;
    for (;;) {
        uint32_t v = atomic_load(w);
        if (!v) { if (atomic_compare_exchange_strong(w, &v, tag | NOS_W)) break; continue; }
        if (!(v & NOS_W)) { uint32_t nv = v | NOS_W; if (!atomic_compare_exchange_strong(w, &v, nv)) continue; v = nv; }
        if ((v & ~NOS_W) == tag && tag != 1 && !atomic_fetch_add(&g_n_selflock, 1))   // Horizon blocks forever here too (non-recursive relock)
            LOG("[nativeos] thread %#x re-locks the critical section %p it holds (lr %#llx): blocks forever, as on Horizon", tag, (void *)w, (unsigned long long)lr);
        if (!tok) { tok = dm_nos_wait_begin(kind, obj, lr); atomic_fetch_add_explicit(&g_n_sleep[kind & 7], 1, memory_order_relaxed); }
        dm_sc_add(SC_LOCK_SLEEP, 1);
        fx_wait(w, v, NULL);
    }
    if (tok) dm_nos_wait_end(tok);
}
static inline void cs_enter(_Atomic uint32_t *w, uint32_t tag, int kind, uint64_t obj, uint64_t lr) {
    dm_sc_add(SC_LOCK, 1);
    if (!cs_try(w, tag)) cs_enter_slow(w, tag, kind, obj, lr);
}
static inline void cs_leave(_Atomic uint32_t *w) { if (atomic_exchange(w, 0) & NOS_W) fx_wake(w, 1); }

// ---------- condition variable (SDK InternalConditionVariable) ----------
// Caller holds cs. Returns 1 = woken (or spurious), 0 = timed out; cs is held again on return. d == NULL: no time limit.
// An expired deadline returns 0 without releasing cs (sdk InternalConditionVariableImplByHorizon::TimedWait: left time < 1)
static int cv_wait(_Atomic uint32_t *cv, _Atomic uint32_t *cs, uint32_t tag, const nos_dl_t *d, int kind, uint64_t obj, uint64_t lr) {
    if (d && dl_expired(d)) return 0;
    uint32_t v = atomic_load(cv);
    while (!(v & 1) && !atomic_compare_exchange_weak(cv, &v, v | 1)) {}
    v |= 1;
    cs_leave(cs);
    void *tok = dm_nos_wait_begin(kind, obj, lr); atomic_fetch_add_explicit(&g_n_sleep[kind & 7], 1, memory_order_relaxed);
    // Signal / Broadcast change the word before they wake, so a return with the word unchanged is a signal (EINTR) or a
    // det-clock poll slice: sleep again. Any change of the word is a wake
    int to = 0;
    while (atomic_load(cv) == v) if ((to = fx_wait(cv, v, d))) break;
    dm_nos_wait_end(tok);
    cs_enter(cs, tag, kind, obj, lr);
    return !to;
}
// [6.1 3.12] _prep: change the word only (under the critical section) and say whether a wake is due; the caller wakes after leaving
// the critical section (DM_NATIVE_OS_FAST), so the woken thread does not run into the lock its waker still holds. A waiter between
// registering and sleeping sees the changed word and does not sleep, so the late wake loses nothing
static inline int cv_signal_prep(_Atomic uint32_t *cv) {
    if (!(atomic_load(cv) & 1)) return 0;
    atomic_fetch_add(cv, 2); return 1;
}
static inline int cv_broadcast_prep(_Atomic uint32_t *cv) {
    uint32_t v = atomic_load(cv);
    if (!(v & 1)) return 0;
    while (!atomic_compare_exchange_weak(cv, &v, (v + 2) & ~1u)) {}
    return 1;
}
static inline void cv_signal(_Atomic uint32_t *cv) { if (cv_signal_prep(cv)) fx_wake(cv, 1); }
static inline void cv_broadcast(_Atomic uint32_t *cv) { if (cv_broadcast_prep(cv)) fx_wake(cv, INT_MAX); }

#define U8(o, off)   (*(volatile uint8_t *)((uint8_t *)(o) + (off)))
#define S32(o, off)  (*(volatile int32_t *)((uint8_t *)(o) + (off)))
#define U32(o, off)  (*(volatile uint32_t *)((uint8_t *)(o) + (off)))
#define U64(o, off)  (*(volatile uint64_t *)((uint8_t *)(o) + (off)))
#define PTR(o, off)  (*(uint8_t *volatile *)((uint8_t *)(o) + (off)))
#define AW(o, off)   ((_Atomic uint32_t *)((uint8_t *)(o) + (off)))
#define LR()         ((uint64_t)(uintptr_t)__builtin_return_address(0))
#define OBJ(o)       ((uint64_t)(uintptr_t)(o))

// The multi-wait object list (Event / Semaphore +0x00, two pointers, self-linked when empty). main links none (no MultiWait
// import); a non-empty list means an SDK holder was linked to one of main's objects: it is not notified here (logged once)
static void mw_check(void *o, const char *what) {
    if (*(void *volatile *)o == o) return;
    static _Atomic int once; if (!atomic_exchange(&once, 1)) LOG("[nativeos] %s %p has multi-wait holders linked: the native path does not notify them", what, o);
}

// ---------- MutexType (0x20) ----------
// +0x00 u8 state (1 initialized)  +0x01 u8 is_recursive  +0x04 s32 lock_level  +0x08 s32 nest_count
// +0x10 ThreadType* owner_thread  +0x18 u32 critical section word
// sdk 0x33fa80 Initialize / 0x33fad0 Finalize / 0x33fae0 Lock / 0x33fb30 TryLock / 0x33fba0 Unlock
static void n_InitializeMutex(void *m, int recursive, int lock_level) {
    atomic_store(AW(m, 0x18), 0);
    U8(m, 1) = recursive & 1; S32(m, 4) = lock_level; S32(m, 8) = 0; PTR(m, 0x10) = NULL; U8(m, 0) = 1;
}
static void n_FinalizeMutex(void *m) { U8(m, 0) = 0; }
static void n_LockMutex(void *m) {
    uint8_t *cur = cur_thread();
    if (!(U8(m, 1) && cur && PTR(m, 0x10) == cur)) cs_enter(AW(m, 0x18), thr_tag(cur), NW_MUTEX, OBJ(m), LR());
    S32(m, 8) = S32(m, 8) + 1; PTR(m, 0x10) = cur;
}
static int n_TryLockMutex(void *m) {
    uint8_t *cur = cur_thread();
    if (!(U8(m, 1) && cur && PTR(m, 0x10) == cur) && !cs_try(AW(m, 0x18), thr_tag(cur))) return 0;
    S32(m, 8) = S32(m, 8) + 1; PTR(m, 0x10) = cur;
    return 1;
}
static void n_UnlockMutex(void *m) {
    int n = S32(m, 8) - 1; S32(m, 8) = n;
    if (n) return;
    PTR(m, 0x10) = NULL; cs_leave(AW(m, 0x18));
}

// ---------- ConditionVariableType (0x08) ----------
// +0x00 u8 state  +0x04 u32 condition word.  sdk 0x33d830 Initialize / 0x33d860 Finalize / 0x33d870 Signal / 0x33d880 Broadcast /
// 0x33d890 Wait / 0x33d910 TimedWait (ConditionVariableStatus: 0 timed out, 1 not). Wait aborts unless the caller owns the mutex;
// it takes one nesting level off (owner cleared at 0) and puts one back after the wait, as the SDK does
static void n_InitializeConditionVariable(void *cv) { atomic_store(AW(cv, 4), 0); U8(cv, 0) = 1; }
static void n_FinalizeConditionVariable(void *cv) { U8(cv, 0) = 0; }
static void n_SignalConditionVariable(void *cv) { dm_sc_add(SC_CV_SIGNAL, 1); nos_log(OP_CV_SIG, cv, 0, thr_tag(cur_thread()), LR()); cv_signal(AW(cv, 4)); }
static void n_BroadcastConditionVariable(void *cv) { dm_sc_add(SC_CV_BCAST, 1); nos_log(OP_CV_BC, cv, 0, thr_tag(cur_thread()), LR()); cv_broadcast(AW(cv, 4)); }
static int cv_mutex_wait(void *cv, void *m, const nos_dl_t *d, int zero, uint64_t lr) {
    uint8_t *cur = cur_thread(); uint32_t tag = thr_tag(cur);
    if (PTR(m, 0x10) != cur) die("[nativeos] WaitConditionVariable(%p, mutex %p) by a thread that does not own the mutex (owner %p, lr %#llx): the SDK aborts here", cv, m, (void *)PTR(m, 0x10), (unsigned long long)lr);
    int n = S32(m, 8) - 1; S32(m, 8) = n; if (!n) PTR(m, 0x10) = NULL;
    dm_sc_add(SC_CV_WAIT, 1);
    nos_log(OP_CV_WAIT, cv, n, tag, lr);
    int r;
    if (zero) { cs_leave(AW(m, 0x18)); cs_enter(AW(m, 0x18), tag, NW_CV, OBJ(cv), lr); r = 0; }   // TimedWait(0): the SDK re-takes the lock
    else r = cv_wait(AW(cv, 4), AW(m, 0x18), tag, d, NW_CV, OBJ(cv), lr);
    S32(m, 8) = S32(m, 8) + 1; PTR(m, 0x10) = cur;
    return r;
}
static void n_WaitConditionVariable(void *cv, void *m) { cv_mutex_wait(cv, m, NULL, 0, LR()); }
static int n_TimedWaitConditionVariable(void *cv, void *m, int64_t ns) {
    nos_dl_t d; if (ns > 0) dl_make(&d, ns); else { d.inf = 0; d.det = 0; d.abs.tv_sec = 0; d.abs.tv_nsec = 0; }   // < 0: already expired
    return cv_mutex_wait(cv, m, &d, ns == 0, LR());
}

// ---------- SemaphoreType (0x28) ----------
// +0x00 multi-wait list (2 pointers)  +0x10 u8 state  +0x14 s32 count  +0x18 s32 max_count  +0x1c u32 critical section
// +0x20 u32 condition (count not zero)  +0x24 u32 [6.1] ours: threads waiting for the count (under the critical section; the SDK's
// struct ends at 0x24, the word is its tail padding, which the SDK's Initialize does not write).  sdk 0x340200 Initialize /
// 0x340250 Finalize / 0x340260 Acquire / 0x3402c0 TryAcquire / 0x340310 TimedAcquire / 0x340450 Release(n) (count += n unchecked,
// Broadcast, as the SDK; DM_NATIVE_OS_FAST: wake min(n, waiters) after leaving the critical section). The ops are logged inside
// the critical section, so the ring's order is the count's order (sem_revert_check read a release logged after a later acquire)
#define SEM_WAITERS(s) U32(s, 0x24)
static void n_InitializeSemaphore(void *s, int init, int max) {
    atomic_store(AW(s, 0x1c), 0); atomic_store(AW(s, 0x20), 0); SEM_WAITERS(s) = 0;
    ((void **)s)[0] = s; ((void **)s)[1] = s;
    S32(s, 0x14) = init; S32(s, 0x18) = max; U8(s, 0x10) = 1;
    nos_log(OP_INIT_SEM, s, init, thr_tag(cur_thread()), LR());
}
static void n_FinalizeSemaphore(void *s) { U8(s, 0x10) = 0; }
// [ETERNAL] count 0 although the newest op on s is a release that left it above 0 (nobody took it): the guest bytes were overwritten.
// Report once per semaphore (at most 32), with the semaphore's bytes and the host writes over it since that release.
void dm_hostwrite_dump(uint64_t a, uint64_t n, uint64_t tick0);
static void sem_revert_check(void *s, uint32_t tag, uint64_t lr) {
    if (!g_log_on) return;
    uint64_t n = atomic_load(&g_ring_n), lo = n > 4096 ? n - 4096 : 0;
#define RLD(f) __atomic_load_n(&e->f, __ATOMIC_RELAXED)
    for (uint64_t k = n; k > lo; k--) { const nos_ev_t *e = &g_ring[(k - 1) & (NOS_RING - 1)];
        if (RLD(obj) != (uint64_t)(uintptr_t)s || RLD(seq) != (uint32_t)(k - 1)) continue;   // (another object's op, or a slot not written yet)
        const int op = RLD(op), v = RLD(v);
        if (op == OP_SLEEP || op == OP_WOKE) continue;
        if (op != OP_SEM_REL || v <= 0) return;
        static _Atomic unsigned told; if (atomic_fetch_add(&told, 1) >= 32) return;
        uint64_t now = nos_tick(), frq = 1000000000;   // [Р1 2.12] nos_tick is CLOCK_MONOTONIC ns off aarch64 (the x86-64 host test t_nativeos)
#if defined(__aarch64__)
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq)); if (!frq) frq = 19200000;
#endif
        const uint32_t *w = (const uint32_t *)s;
        LOG("[nativeos] semaphore %p count reverted: released to %d by thread %#x (lr %#llx) %.3f ms ago, now 0 at acquire by %#x (lr %#llx); bytes %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x",
            s, v, RLD(tid), (unsigned long long)RLD(lr), (double)(now - RLD(tick)) * 1000.0 / (double)frq, tag, (unsigned long long)lr, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9]);
        dm_hostwrite_dump((uint64_t)(uintptr_t)s, 0x28, RLD(tick));
        return; }
#undef RLD
}
// one wait for the count (holding the critical section; counted as a waiter while away): 1 woken, 0 timed out
static int sem_wait_once(void *s, uint32_t tag, const nos_dl_t *d, uint64_t lr) {
    SEM_WAITERS(s) = SEM_WAITERS(s) + 1; dm_sc_add(SC_SEM_SLEEP, 1);
    const int r = cv_wait(AW(s, 0x20), AW(s, 0x1c), tag, d, NW_SEM, OBJ(s), lr);
    SEM_WAITERS(s) = SEM_WAITERS(s) - 1;
    if (r && !S32(s, 0x14)) dm_sc_add(SC_SEM_SPURIOUS, 1);
    return r;
}
static void n_AcquireSemaphore(void *s) {
    uint32_t tag = thr_tag(cur_thread()); uint64_t lr = LR();
    dm_sc_add(SC_SEM_ACQ, 1);
    cs_enter(AW(s, 0x1c), tag, NW_SEM, OBJ(s), lr);
    if (!S32(s, 0x14)) { sem_revert_check(s, tag, lr); nos_log(OP_SLEEP, s, 0, tag, lr); do sem_wait_once(s, tag, NULL, lr); while (!S32(s, 0x14)); }
    int c = S32(s, 0x14) - 1; S32(s, 0x14) = c;
    nos_log(OP_SEM_ACQ, s, c, tag, lr);
    cs_leave(AW(s, 0x1c));
}
static int n_TryAcquireSemaphore(void *s) {
    uint32_t tag = thr_tag(cur_thread()); uint64_t lr = LR();
    dm_sc_add(SC_SEM_ACQ, 1);
    cs_enter(AW(s, 0x1c), tag, NW_SEM, OBJ(s), lr);
    int c = S32(s, 0x14), r = c != 0;
    if (r) S32(s, 0x14) = --c;
    nos_log(OP_SEM_TRY, s, r ? c : -1, tag, lr);
    cs_leave(AW(s, 0x1c));
    return r;
}
static int n_TimedAcquireSemaphore(void *s, int64_t ns) {
    uint32_t tag = thr_tag(cur_thread()); uint64_t lr = LR();
    dm_sc_add(SC_SEM_ACQ, 1);
    nos_dl_t d; if (ns > 0) dl_make(&d, ns);
    cs_enter(AW(s, 0x1c), tag, NW_SEM, OBJ(s), lr);
    int r = 0, c = S32(s, 0x14);
    if (!c && ns > 0) {
        nos_log(OP_SLEEP, s, 0, tag, lr);
        while (!(c = S32(s, 0x14)) && sem_wait_once(s, tag, &d, lr)) {}
        c = S32(s, 0x14);
    }
    if (c) { S32(s, 0x14) = --c; r = 1; }
    nos_log(OP_SEM_TIMED, s, r ? c : -1, tag, lr);
    cs_leave(AW(s, 0x1c));
    return r;
}
static void n_ReleaseSemaphore(void *s, int n) {
    uint32_t tag = thr_tag(cur_thread()); uint64_t lr = LR();
    dm_sc_add(SC_SEM_REL, 1);
    cs_enter(AW(s, 0x1c), tag, NW_SEM, OBJ(s), lr);
    int c = S32(s, 0x14) + n; S32(s, 0x14) = c;
    int wake = 0; const uint32_t w = SEM_WAITERS(s);
    if (!w) dm_sc_add(SC_SEM_REL_NOWAIT, 1);
    if (!g_wake) { cv_broadcast(AW(s, 0x20)); dm_sc_add(SC_SEM_WAKE, w); }   // (every waiter, as the SDK)
    else if (n > 0 && w && cv_signal_prep(AW(s, 0x20))) wake = (uint32_t)n < w ? n : (int)w;   // (a waiter that registered set bit 0)
    mw_check(s, "SemaphoreType");
    nos_log(OP_SEM_REL, s, c, tag, lr);
    cs_leave(AW(s, 0x1c));
    if (wake) { dm_sc_add(SC_SEM_WAKE, (uint64_t)wake); fx_wake(AW(s, 0x20), wake); }
}

// ---------- EventType (0x28) ----------
// +0x00 multi-wait list  +0x10 u8 signaled  +0x11 u8 initially_signaled  +0x12 u8 clear_mode (1 auto, 0 manual)  +0x13 u8 state
// +0x14 u32 broadcast counter low  +0x18 u32 high  +0x1c u32 critical section  +0x20 u32 condition (signaled).
// sdk 0x33da00 Initialize / 0x33da60 Finalize / 0x33da70 Signal (already set: nothing; clear mode != 0: Signal one, else counter
// + 1 and Broadcast) / 0x33db10 Clear / 0x33db40 Wait (until signaled or the counter moves; clear mode 1 clears) / 0x33dbc0 TryWait
// / 0x33dc10 TimedWait
static inline uint64_t ev_counter(void *e) { return (uint64_t)U32(e, 0x14) | (uint64_t)U32(e, 0x18) << 32; }
static void n_InitializeEvent(void *e, int signaled, int mode) {
    atomic_store(AW(e, 0x1c), 0); atomic_store(AW(e, 0x20), 0);
    ((void **)e)[0] = e; ((void **)e)[1] = e;
    U8(e, 0x10) = signaled & 1; U8(e, 0x11) = signaled & 1; U8(e, 0x12) = (uint8_t)mode; U32(e, 0x14) = 0; U32(e, 0x18) = 0; U8(e, 0x13) = 1;   // ([6.1] the counter at +0x14 is not 8-aligned: two words)
    nos_log(OP_INIT_EV, e, (signaled & 1) | (mode & 0xff) << 1, thr_tag(cur_thread()), LR());
}
static void n_FinalizeEvent(void *e) { U8(e, 0x13) = 0; }
static void n_SignalEvent(void *e) {
    uint32_t tag = thr_tag(cur_thread()); uint64_t lr = LR();
    dm_sc_add(SC_EV_SIG, 1);
    cs_enter(AW(e, 0x1c), tag, NW_EVENT, OBJ(e), lr);
    int was = U8(e, 0x10), wake = 0;   // [6.1] DM_NATIVE_OS_WAKE: 1 / INT_MAX woken after leaving the critical section
    if (!was) {
        U8(e, 0x10) = 1;
        if (U8(e, 0x12)) { if (!g_wake) cv_signal(AW(e, 0x20)); else if (cv_signal_prep(AW(e, 0x20))) wake = 1; }
        else { uint64_t c = ev_counter(e) + 1; U32(e, 0x14) = (uint32_t)c; U32(e, 0x18) = (uint32_t)(c >> 32);
               if (!g_wake) cv_broadcast(AW(e, 0x20)); else if (cv_broadcast_prep(AW(e, 0x20))) wake = INT_MAX; }
        mw_check(e, "EventType");
    }
    cs_leave(AW(e, 0x1c));
    if (wake) fx_wake(AW(e, 0x20), wake);
    nos_log(OP_EV_SIG, e, was, tag, lr);
}
static void n_ClearEvent(void *e) {
    uint32_t tag = thr_tag(cur_thread()); uint64_t lr = LR();
    cs_enter(AW(e, 0x1c), tag, NW_EVENT, OBJ(e), lr);
    int was = U8(e, 0x10); U8(e, 0x10) = 0;
    cs_leave(AW(e, 0x1c));
    nos_log(OP_EV_CLR, e, was, tag, lr);
}
static int ev_wait(void *e, int64_t ns, int timed, uint64_t lr) {   // timed: ns <= 0 = no wait
    uint32_t tag = thr_tag(cur_thread());
    dm_sc_add(SC_EV_WAIT, 1);
    nos_dl_t d; if (timed && ns > 0) dl_make(&d, ns);
    cs_enter(AW(e, 0x1c), tag, NW_EVENT, OBJ(e), lr);
    int r = 1;
    if (!U8(e, 0x10)) {
        uint64_t c0 = ev_counter(e);
        if (timed && ns <= 0) r = 0;
        else {
            nos_log(OP_SLEEP, e, 0, tag, lr);
            while (!U8(e, 0x10) && ev_counter(e) == c0) {
                dm_sc_add(SC_EV_SLEEP, 1);
                if (!cv_wait(AW(e, 0x20), AW(e, 0x1c), tag, timed ? &d : NULL, NW_EVENT, OBJ(e), lr)) { r = 0; break; }
                if (!U8(e, 0x10) && ev_counter(e) == c0) dm_sc_add(SC_EV_SPURIOUS, 1);
            }
        }
    }
    if (r && U8(e, 0x12) == 1) U8(e, 0x10) = 0;
    cs_leave(AW(e, 0x1c));
    nos_log(timed ? OP_EV_TIMED : OP_EV_WAIT, e, r, tag, lr);
    return r;
}
static void n_WaitEvent(void *e) { ev_wait(e, 0, 0, LR()); }
static int n_TimedWaitEvent(void *e, int64_t ns) { return ev_wait(e, ns, 1, LR()); }
static int n_TryWaitEvent(void *e) {
    uint32_t tag = thr_tag(cur_thread()); uint64_t lr = LR();
    dm_sc_add(SC_EV_WAIT, 1);
    cs_enter(AW(e, 0x1c), tag, NW_EVENT, OBJ(e), lr);
    int was = U8(e, 0x10);
    if (U8(e, 0x12) == 1) U8(e, 0x10) = 0;
    cs_leave(AW(e, 0x1c));
    nos_log(OP_EV_TRY, e, was != 0, tag, lr);
    return was != 0;
}

// ---------- ReaderWriterLockType (0x30) ----------
// +0x00 u32 critical section  +0x04 u32 counter: bits 0-14 read lock count, bit 15 write locked, bits 16-23 read lock waiters,
// bits 24-31 write lock waiters  +0x08 u32 write lock count (the owner's nesting)  +0x10 u8 state  +0x18 ThreadType* owner
// +0x24 u32 condition (readers)  +0x28 u32 condition (writers). The SDK (detail::ReaderWriterLockImplByHorizon) updates the
// 64-bit word at +0 lock-free and a writer holds the critical section for its whole write section; here the counter is plain
// state under a briefly held critical section, with the same rules: writers first (a reader waits while write locked or a writer
// waits), the owner may nest write locks and take read locks, the lock is released when both its counts reach 0, a released write
// lock wakes one writer, else every reader
// [6.1] the owner is read outside the critical section (the owner's own nesting check, as the SDK): relaxed atomics on both sides
#define RW_OWNER(l)          __atomic_load_n((uint8_t **)((uint8_t *)(l) + 0x18), __ATOMIC_RELAXED)
#define RW_OWNER_SET(l, v)   __atomic_store_n((uint8_t **)((uint8_t *)(l) + 0x18), (uint8_t *)(v), __ATOMIC_RELAXED)
#define RW_RC(c) ((c) & 0x7fffu)
#define RW_WL    0x8000u
#define RW_RWT(c) (((c) >> 16) & 0xffu)
#define RW_WWT(c) ((c) >> 24)
static void n_InitializeReaderWriterLock(void *l) {
    atomic_store(AW(l, 0), 0); atomic_store(AW(l, 0x24), 0); atomic_store(AW(l, 0x28), 0);
    U32(l, 4) = 0; U32(l, 8) = 0; RW_OWNER_SET(l, NULL); U8(l, 0x10) = 1;
}
static void n_FinalizeReaderWriterLock(void *l) { U8(l, 0x10) = 0; }
static void rw_release_write_locked(void *l) {   // holding the critical section
    uint32_t c = U32(l, 4);
    if (RW_RC(c) || U32(l, 8)) return;
    RW_OWNER_SET(l, NULL); U32(l, 4) = c & ~RW_WL;
    if (RW_WWT(c)) cv_signal(AW(l, 0x28)); else if (RW_RWT(c)) cv_broadcast(AW(l, 0x24));
}
static void n_AcquireReadLock(void *l) {
    uint8_t *cur = cur_thread(); uint32_t tag = thr_tag(cur); uint64_t lr = LR();
    dm_sc_add(SC_RW, 1);
    cs_enter(AW(l, 0), tag, NW_RW_READ, OBJ(l), lr);
    if (!(cur && RW_OWNER(l) == cur))
        while ((U32(l, 4) & RW_WL) || RW_WWT(U32(l, 4))) {
            U32(l, 4) += 1u << 16; dm_sc_add(SC_RW_SLEEP, 1); cv_wait(AW(l, 0x24), AW(l, 0), tag, NULL, NW_RW_READ, OBJ(l), lr); U32(l, 4) -= 1u << 16;
        }
    U32(l, 4) += 1;
    cs_leave(AW(l, 0));
}
static void n_ReleaseReadLock(void *l) {
    uint8_t *cur = cur_thread();
    cs_enter(AW(l, 0), thr_tag(cur), NW_RW_READ, OBJ(l), LR());
    uint32_t c = U32(l, 4) - 1; U32(l, 4) = c;
    if (cur && RW_OWNER(l) == cur) rw_release_write_locked(l);
    else if (!RW_RC(c) && RW_WWT(c)) cv_signal(AW(l, 0x28));
    cs_leave(AW(l, 0));
}
static void n_AcquireWriteLock(void *l) {
    uint8_t *cur = cur_thread(); uint32_t tag = thr_tag(cur); uint64_t lr = LR();
    dm_sc_add(SC_RW, 1);
    if (cur && RW_OWNER(l) == cur) { U32(l, 8) += 1; return; }
    cs_enter(AW(l, 0), tag, NW_RW_WRITE, OBJ(l), lr);
    while (RW_RC(U32(l, 4)) || (U32(l, 4) & RW_WL)) {
        U32(l, 4) += 1u << 24; dm_sc_add(SC_RW_SLEEP, 1); cv_wait(AW(l, 0x28), AW(l, 0), tag, NULL, NW_RW_WRITE, OBJ(l), lr); U32(l, 4) -= 1u << 24;
    }
    U32(l, 4) |= RW_WL; RW_OWNER_SET(l, cur); U32(l, 8) = 1;
    cs_leave(AW(l, 0));
}
static void n_ReleaseWriteLock(void *l) {
    uint8_t *cur = cur_thread(); uint64_t lr = LR();
    if (RW_OWNER(l) != cur) die("[nativeos] ReleaseWriteLock(%p) by a thread that does not own it (owner %p, lr %#llx): the SDK aborts here", l, (void *)RW_OWNER(l), (unsigned long long)lr);
    cs_enter(AW(l, 0), thr_tag(cur), NW_RW_WRITE, OBJ(l), lr);
    U32(l, 8) -= 1; rw_release_write_locked(l);
    cs_leave(AW(l, 0));
}

// ---------- binding ----------
typedef struct { const char *name; void *fn; unsigned fam; } nos_ent_t;
static const nos_ent_t g_tab[] = {
    {"_ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi", (void *)n_InitializeMutex, FAM_MUTEX},
    {"_ZN2nn2os13FinalizeMutexEPNS0_9MutexTypeE", (void *)n_FinalizeMutex, FAM_MUTEX},
    {"_ZN2nn2os9LockMutexEPNS0_9MutexTypeE", (void *)n_LockMutex, FAM_MUTEX},
    {"_ZN2nn2os12TryLockMutexEPNS0_9MutexTypeE", (void *)n_TryLockMutex, FAM_MUTEX},
    {"_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE", (void *)n_UnlockMutex, FAM_MUTEX},
    {"_ZN2nn2os27InitializeConditionVariableEPNS0_21ConditionVariableTypeE", (void *)n_InitializeConditionVariable, FAM_MUTEX},
    {"_ZN2nn2os25FinalizeConditionVariableEPNS0_21ConditionVariableTypeE", (void *)n_FinalizeConditionVariable, FAM_MUTEX},
    {"_ZN2nn2os23SignalConditionVariableEPNS0_21ConditionVariableTypeE", (void *)n_SignalConditionVariable, FAM_MUTEX},
    {"_ZN2nn2os26BroadcastConditionVariableEPNS0_21ConditionVariableTypeE", (void *)n_BroadcastConditionVariable, FAM_MUTEX},
    {"_ZN2nn2os21WaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeE", (void *)n_WaitConditionVariable, FAM_MUTEX},
    {"_ZN2nn2os26TimedWaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeENS_8TimeSpanE", (void *)n_TimedWaitConditionVariable, FAM_MUTEX},
    {"_ZN2nn2os19InitializeSemaphoreEPNS0_13SemaphoreTypeEii", (void *)n_InitializeSemaphore, FAM_SEM},
    {"_ZN2nn2os17FinalizeSemaphoreEPNS0_13SemaphoreTypeE", (void *)n_FinalizeSemaphore, FAM_SEM},
    {"_ZN2nn2os16AcquireSemaphoreEPNS0_13SemaphoreTypeE", (void *)n_AcquireSemaphore, FAM_SEM},
    {"_ZN2nn2os19TryAcquireSemaphoreEPNS0_13SemaphoreTypeE", (void *)n_TryAcquireSemaphore, FAM_SEM},
    {"_ZN2nn2os21TimedAcquireSemaphoreEPNS0_13SemaphoreTypeENS_8TimeSpanE", (void *)n_TimedAcquireSemaphore, FAM_SEM},
    {"_ZN2nn2os16ReleaseSemaphoreEPNS0_13SemaphoreTypeEi", (void *)n_ReleaseSemaphore, FAM_SEM},
    {"_ZN2nn2os15InitializeEventEPNS0_9EventTypeEbNS0_14EventClearModeE", (void *)n_InitializeEvent, FAM_EVENT},
    {"_ZN2nn2os13FinalizeEventEPNS0_9EventTypeE", (void *)n_FinalizeEvent, FAM_EVENT},
    {"_ZN2nn2os11SignalEventEPNS0_9EventTypeE", (void *)n_SignalEvent, FAM_EVENT},
    {"_ZN2nn2os10ClearEventEPNS0_9EventTypeE", (void *)n_ClearEvent, FAM_EVENT},
    {"_ZN2nn2os9WaitEventEPNS0_9EventTypeE", (void *)n_WaitEvent, FAM_EVENT},
    {"_ZN2nn2os12TryWaitEventEPNS0_9EventTypeE", (void *)n_TryWaitEvent, FAM_EVENT},
    {"_ZN2nn2os14TimedWaitEventEPNS0_9EventTypeENS_8TimeSpanE", (void *)n_TimedWaitEvent, FAM_EVENT},
    {"_ZN2nn2os26InitializeReaderWriterLockEPNS0_20ReaderWriterLockTypeE", (void *)n_InitializeReaderWriterLock, FAM_RW},
    {"_ZN2nn2os24FinalizeReaderWriterLockEPNS0_20ReaderWriterLockTypeE", (void *)n_FinalizeReaderWriterLock, FAM_RW},
    {"_ZN2nn2os15AcquireReadLockEPNS0_20ReaderWriterLockTypeE", (void *)n_AcquireReadLock, FAM_RW},
    {"_ZN2nn2os15ReleaseReadLockEPNS0_20ReaderWriterLockTypeE", (void *)n_ReleaseReadLock, FAM_RW},
    {"_ZN2nn2os16AcquireWriteLockEPNS0_20ReaderWriterLockTypeE", (void *)n_AcquireWriteLock, FAM_RW},
    {"_ZN2nn2os16ReleaseWriteLockEPNS0_20ReaderWriterLockTypeE", (void *)n_ReleaseWriteLock, FAM_RW},
};
enum { NOS_N = sizeof g_tab / sizeof *g_tab };
static unsigned char g_hit[NOS_N];
static int g_init = -1;
static void nos_init(void) {
    const char *e = getenv("DM_NATIVE_OS");
    g_fam = 0;
    if (!e || !*e) g_fam = FAM_MUTEX | FAM_SEM | FAM_EVENT | FAM_RW;   // [6.1 3.12] default on
    else if (strcmp(e, "0")) {
        if (!strcmp(e, "1") || !strcmp(e, "all")) g_fam = FAM_MUTEX | FAM_SEM | FAM_EVENT | FAM_RW;
        else {
            if (strstr(e, "mutex")) g_fam |= FAM_MUTEX;
            if (strstr(e, "sem")) g_fam |= FAM_SEM;
            if (strstr(e, "event")) g_fam |= FAM_EVENT;
            if (strstr(e, "rw")) g_fam |= FAM_RW;
            if (!g_fam) LOG("[nativeos] DM_NATIVE_OS=%s: no family named (mutex, sem, event, rw, or 1 = all): off", e);
        }
    }
    if ((e = getenv("DM_NATIVE_OS_SPIN")) && *e) g_spin = atoi(e) < 0 ? 0 : atoi(e);
    if ((e = getenv("DM_NATIVE_OS_LOG")) && *e == '0') g_log_on = 0;
    g_fast = !((e = getenv("DM_NATIVE_OS_FAST")) && *e == '0');   // [6.1 3.12]
    g_wake = (e = getenv("DM_NATIVE_OS_WAKE")) && *e == '1';
    g_init = 1;
}
// loader.c relocate(): main's imports only. NULL = not replaced
void *dm_nativeos_lookup(const char *name) {
    if (g_init < 0) nos_init();
    if (!g_fam || strncmp(name, "_ZN2nn2os", 9)) return NULL;
    for (int i = 0; i < NOS_N; i++) if ((g_tab[i].fam & g_fam) && !strcmp(g_tab[i].name, name)) { g_hit[i] = 1; return g_tab[i].fn; }
    return NULL;
}
// [ETERNAL] the job-queue watchdog (hle_svc.c) wakes a job worker from a host thread (no guest thread: tag 1)
int dm_nativeos_sem_release(void *s, int n) { if (!(g_fam & FAM_SEM)) return 0; n_ReleaseSemaphore(s, n); return 1; }
void dm_nativeos_report(void) {   // after relocation: one line with what was bound
    if (g_init < 0) nos_init();
    if (!g_fam) { LOG("[nativeos] DM_NATIVE_OS=0: main's nn::os objects on the SDK and the emulated kernel (G)"); return; }
    char ln[1600]; int p = 0, n = 0;
    for (int i = 0; i < NOS_N && p < (int)sizeof ln - 80; i++) if (g_hit[i]) {
        const char *s = g_tab[i].name + 9; while (*s >= '0' && *s <= '9') s++;   // _ZN2nn2os<len><Name>...
        int len = atoi(g_tab[i].name + 9); p += snprintf(ln + p, sizeof ln - p, "%s%.*s", n++ ? " " : "", len, s);
    }
    const char *e = getenv("DM_NATIVE_OS");
    LOG("[nativeos] DM_NATIVE_OS=%s: %d main imports on host futexes (families %s%s%s%s, spin %d, op ring %s; DM_NATIVE_OS_FAST=%d: %s; DM_NATIVE_OS_WAKE=%d: %s): %s",
        e && *e ? e : "1 (default)", n, g_fam & FAM_MUTEX ? "mutex+cv " : "", g_fam & FAM_SEM ? "sem " : "", g_fam & FAM_EVENT ? "event " : "", g_fam & FAM_RW ? "rw " : "",
        g_spin, g_log_on ? "on" : "off", g_fast, g_fast ? "sleeps without G" : "G around every sleep", g_wake,
        g_wake ? "a semaphore release wakes min(n, waiters), releases and event signals wake after the critical section" : "the SDK's wakes (Broadcast inside the critical section)", n ? ln : "(none)");
}
// The hang dump (hle_thread.c svc_thread_dump): the objects native waiters sleep on (their raw state and the op ring entries for
// them), then the last ring entries
void dm_nativeos_dump(const uint64_t *objs, const uint32_t *tids, int n) {
    if (g_init < 0 || !g_fam) return;
    uint64_t rn = atomic_load(&g_ring_n), lo = rn > NOS_RING ? rn - NOS_RING : 0, last = rn ? g_ring[(rn - 1) & (NOS_RING - 1)].tick : 0, frq = 1000000000;
#if defined(__aarch64__)
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq)); if (!frq) frq = 19200000;
#endif
    fprintf(stderr, "[dm] nativeos: %llu ring ops; sleeps mutex %llu cv %llu sem %llu event %llu rw-read %llu rw-write %llu; self re-locks %llu\n",
            (unsigned long long)rn, (unsigned long long)g_n_sleep[NW_MUTEX], (unsigned long long)g_n_sleep[NW_CV], (unsigned long long)g_n_sleep[NW_SEM],
            (unsigned long long)g_n_sleep[NW_EVENT], (unsigned long long)g_n_sleep[NW_RW_READ], (unsigned long long)g_n_sleep[NW_RW_WRITE], (unsigned long long)g_n_selflock);
    for (int i = 0; i < n; i++) {
        const uint32_t *w = (const uint32_t *)(uintptr_t)objs[i];
        fprintf(stderr, "[dm] nativeos: thread %#x sleeps on %#llx: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n", tids[i], (unsigned long long)objs[i],
                w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11]);
        int c = 0;
        for (uint64_t k = rn; k > lo && c < 24; k--) { const nos_ev_t *e = &g_ring[(k - 1) & (NOS_RING - 1)]; if (e->obj != objs[i]) continue; c++;
            fprintf(stderr, "[dm]   -%.3f ms %#x %s v=%d lr=%#llx\n", (double)(last - e->tick) * 1000.0 / (double)frq, e->tid, g_opname[e->op < 17 ? e->op : 0], e->v, (unsigned long long)e->lr); }
    }
    fprintf(stderr, "[dm] nativeos: last 32 ops:\n");
    for (uint64_t k = rn; k > lo && k + 32 > rn; k--) { const nos_ev_t *e = &g_ring[(k - 1) & (NOS_RING - 1)];
        fprintf(stderr, "[dm]   -%.3f ms %#x %s %#llx v=%d lr=%#llx\n", (double)(last - e->tick) * 1000.0 / (double)frq, e->tid, g_opname[e->op < 17 ? e->op : 0], (unsigned long long)e->obj, e->v, (unsigned long long)e->lr); }
}
// [Р1 2.12] the hang watch's report (hle_thread.c dm_thread_hang_report): the last n ring ops of one guest thread (tid = its handle),
// newest first, on one line. The ring holds ~256K ops: a thread asleep for long may have none left
void dm_nativeos_thread_ops(FILE *f, uint32_t tid, int n) {
    if (g_init < 0 || !g_fam || !g_log_on || n <= 0) return;
    uint64_t rn = atomic_load(&g_ring_n), lo = rn > NOS_RING ? rn - NOS_RING : 0, last = rn ? g_ring[(rn - 1) & (NOS_RING - 1)].tick : 0, frq = 1000000000;
#if defined(__aarch64__)
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq)); if (!frq) frq = 19200000;
#endif
    int c = 0;
    for (uint64_t k = rn; k > lo && c < n; k--) {
        const nos_ev_t *e = &g_ring[(k - 1) & (NOS_RING - 1)];
        if (e->tid != tid) continue;
        if (!c++) fprintf(f, "  own DM_NATIVE_OS ops (newest first, ms before the ring's last op):");
        fprintf(f, " [-%.1f ms %s %#llx v=%d lr=%#llx]", (double)(last - e->tick) * 1000.0 / (double)frq, g_opname[e->op < 17 ? e->op : 0], (unsigned long long)e->obj, e->v, (unsigned long long)e->lr);
    }
    if (c) fputc('\n', f);
}
#else   // no futexes on this host: never bound
void *dm_nativeos_lookup(const char *name) { (void)name; return NULL; }
void dm_nativeos_report(void) {}
void dm_nativeos_dump(const uint64_t *objs, const uint32_t *tids, int n) { (void)objs; (void)tids; (void)n; }
int dm_nativeos_sem_release(void *s, int n) { (void)s; (void)n; return 0; }
#endif
