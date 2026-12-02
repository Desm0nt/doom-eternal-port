// [ETERNAL] DM_NATIVE_OS primitives (hle_nativeos.c) under many threads: layouts the SDK writes, mutex / recursive mutex,
// condition variable producer-consumer and timeouts, semaphore count limits / Release(n) / lost wake-ups / timeouts, auto-clear
// event (one waiter per signal, cleared), manual-clear event (broadcast, stays set, the generation counter wakes waiters even
// when cleared at once), timed / try waits, reader-writer lock exclusion and owner nesting, the det-clock timeout path, and
// that every futex sleep is wrapped in a balanced dm_nos_wait_begin / _end.
// [6.1 3.12] DM_NATIVE_OS unset = on, 0 = off, a family list; the whole suite once with DM_NATIVE_OS_WAKE=1 (release wakes min(n, waiters)
// after the critical section) and once with 0 (the SDK's broadcasts); the job-queue herd: one semaphore, several sleepers, units released
// one / two / three at a time - every unit taken, threads woken <= units released (WAKE=1), wakes that found the count 0 (census counters);
// NOS_BENCH=1: the job-queue pattern timed under both wake policies (medians of 7).
// Linux only (futexes): make -C dm/host/tests nativeos  (or: cc -O2 -pthread -o t_nativeos t_nativeos.c && ./t_nativeos)
#define DM_NATIVEOS_TEST 1
#define DM_SC_STORAGE 1   // [6.1] the census counters (hle_svc_census.h) live here
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#define LOG(...) do { fprintf(stderr, "[t] " __VA_ARGS__); fputc('\n', stderr); } while (0)
#define die(...) do { LOG("FATAL " __VA_ARGS__); abort(); } while (0)

pthread_key_t g_keytlr;
static _Atomic long g_begin, g_end, g_inwait;
static int g_det;
void *dm_nos_wait_begin(int kind, uint64_t obj, uint64_t lr) { (void)kind; (void)obj; (void)lr; g_begin++; g_inwait++; return (void *)1; }
void dm_nos_wait_end(void *tok) { if (tok != (void *)1) abort(); g_end++; g_inwait--; }
int dm_detclock_enabled(void) { return g_det; }
static uint64_t mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
uint64_t guest_ns(void) { return mono_ns(); }
void dm_hostwrite_dump(uint64_t a, uint64_t n, uint64_t tick0) { (void)a; (void)n; (void)tick0; }   // [Р1 2.12] hle_svc.c's (the semaphore revert check)
#include "../hle_nativeos.c"

static int g_fail; static const char *g_test = "init";
#define CHECK(c, ...) do { if (!(c)) { g_fail++; LOG("FAIL %s:%d [%s] " #c " ", __FILE__, __LINE__, g_test); LOG(__VA_ARGS__); } } while (0)
static void on_alarm(int s) { (void)s; static const char m[] = "[t] HANG (watchdog)\n"; if (write(2, m, sizeof m - 1) < 0) _exit(3); fprintf(stderr, "[t] in test %s\n", g_test); _exit(2); }
static void msleep(int ms) { struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000}; nanosleep(&ts, 0); }

// fake guest thread: ThreadLocalRegion with the ThreadType* at +0x1f8, the handle at ThreadType+0x1b0
static _Atomic uint32_t g_next_handle = 0x1001;
static void thr_setup(void) {
    uint8_t *tlr = calloc(1, 0x200 + 0x400);
    *(uint8_t **)(tlr + 0x1f8) = tlr + 0x200;
    *(uint32_t *)(tlr + 0x200 + 0x1b0) = atomic_fetch_add(&g_next_handle, 1);
    pthread_setspecific(g_keytlr, tlr);
}
typedef struct { void *(*fn)(void *); void *arg; } tstart_t;
static void *tramp(void *p) { tstart_t s = *(tstart_t *)p; free(p); thr_setup(); return s.fn(s.arg); }
static pthread_t spawn(void *(*fn)(void *), void *arg) {
    pthread_t t; tstart_t *s = malloc(sizeof *s); s->fn = fn; s->arg = arg;
    if (pthread_create(&t, NULL, tramp, s)) die("pthread_create");
    return t;
}
static _Alignas(64) uint8_t g_obj[16][0x40];
static uint64_t ld64u(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }   // [6.1] the event counter at +0x14 is not 8-aligned

// ---------- layouts ----------
static void t_layout(void) {
    g_test = "layout";
    uint8_t *m = g_obj[0], *cv = g_obj[1], *s = g_obj[2], *e = g_obj[3], *l = g_obj[4];
    memset(m, 0xcc, 0x40); n_InitializeMutex(m, 0x101 /* only bit 0 counts */, 7);
    CHECK(m[0] == 1 && m[1] == 1 && *(int32_t *)(m + 4) == 7 && *(int32_t *)(m + 8) == 0 && *(void **)(m + 0x10) == NULL && *(uint32_t *)(m + 0x18) == 0 && m[0x20] == 0xcc, "mutex layout");
    n_FinalizeMutex(m); CHECK(m[0] == 0, "mutex finalize");
    memset(cv, 0xcc, 0x40); n_InitializeConditionVariable(cv);
    CHECK(cv[0] == 1 && *(uint32_t *)(cv + 4) == 0 && cv[8] == 0xcc, "cv layout");
    memset(s, 0xcc, 0x40); n_InitializeSemaphore(s, 2, 5);
    CHECK(((void **)s)[0] == s && ((void **)s)[1] == s && s[0x10] == 1 && *(int32_t *)(s + 0x14) == 2 && *(int32_t *)(s + 0x18) == 5 &&
          *(uint32_t *)(s + 0x1c) == 0 && *(uint32_t *)(s + 0x20) == 0 && s[0x28] == 0xcc, "semaphore layout");
    memset(e, 0xcc, 0x40); n_InitializeEvent(e, 3 /* bit 0 */, 1);
    CHECK(((void **)e)[0] == e && e[0x10] == 1 && e[0x11] == 1 && e[0x12] == 1 && e[0x13] == 1 && ld64u(e + 0x14) == 0 &&
          *(uint32_t *)(e + 0x1c) == 0 && *(uint32_t *)(e + 0x20) == 0 && e[0x28] == 0xcc, "event layout");
    n_FinalizeEvent(e); CHECK(e[0x13] == 0, "event finalize");
    memset(l, 0xcc, 0x40); n_InitializeReaderWriterLock(l);
    CHECK(*(uint32_t *)l == 0 && *(uint32_t *)(l + 4) == 0 && *(uint32_t *)(l + 8) == 0 && l[0x10] == 1 && *(void **)(l + 0x18) == NULL &&
          *(uint32_t *)(l + 0x24) == 0 && *(uint32_t *)(l + 0x28) == 0, "rw layout");
}

// ---------- mutex ----------
static long g_counter;
enum { MT = 8, MN = 200000 };
static void *mutex_worker(void *a) {
    uint8_t *m = a;
    for (int i = 0; i < MN; i++) {
        if (i & 3) n_LockMutex(m); else while (!n_TryLockMutex(m)) {}
        long c = g_counter; g_counter = c + 1;
        n_UnlockMutex(m);
    }
    return NULL;
}
static _Atomic int g_flag1;
static void *recursive_other(void *a) {
    uint8_t *m = a;
    int got = n_TryLockMutex(m);
    if (got) n_UnlockMutex(m);
    atomic_store(&g_flag1, got ? 1 : 2);
    return NULL;
}
static void t_mutex(void) {
    g_test = "mutex";
    uint8_t *m = g_obj[5]; n_InitializeMutex(m, 0, 0); g_counter = 0;
    pthread_t t[MT]; for (int i = 0; i < MT; i++) t[i] = spawn(mutex_worker, m);
    for (int i = 0; i < MT; i++) pthread_join(t[i], 0);
    CHECK(g_counter == (long)MT * MN, "counter %ld", g_counter);
    CHECK(*(uint32_t *)(m + 0x18) == 0 && *(int32_t *)(m + 8) == 0 && *(void **)(m + 0x10) == NULL, "mutex left %#x nest %d", *(uint32_t *)(m + 0x18), *(int32_t *)(m + 8));
    g_test = "recursive mutex";
    uint8_t *r = g_obj[6]; n_InitializeMutex(r, 1, 0);
    n_LockMutex(r); n_LockMutex(r); CHECK(n_TryLockMutex(r) == 1, "recursive trylock");
    CHECK(*(int32_t *)(r + 8) == 3 && *(uint8_t **)(r + 0x10) == cur_thread() && (*(uint32_t *)(r + 0x18) & ~NOS_W) == thr_tag(cur_thread()), "nest 3, owner, tag");
    n_UnlockMutex(r); n_UnlockMutex(r);
    atomic_store(&g_flag1, 0); pthread_join(spawn(recursive_other, r), 0);
    CHECK(atomic_load(&g_flag1) == 2, "another thread locked a held recursive mutex");
    n_UnlockMutex(r);
    atomic_store(&g_flag1, 0); pthread_join(spawn(recursive_other, r), 0);
    CHECK(atomic_load(&g_flag1) == 1, "released recursive mutex not lockable");
    CHECK(n_TryLockMutex(m) == 1, "trylock free"); n_UnlockMutex(m);
}

// ---------- condition variable ----------
enum { QCAP = 8, PT = 4, CT = 4, PER = 25000 };
static struct { int buf[QCAP], head, tail, n; long sum; int done; } g_q;
static uint8_t *g_qm, *g_qne, *g_qnf;
static void *producer(void *a) {
    long base = (long)(intptr_t)a;
    for (int i = 1; i <= PER; i++) {
        n_LockMutex(g_qm);
        while (g_q.n == QCAP) n_WaitConditionVariable(g_qnf, g_qm);
        g_q.buf[g_q.tail] = (int)(base + i); g_q.tail = (g_q.tail + 1) % QCAP; g_q.n++;
        if (i & 1) n_SignalConditionVariable(g_qne); else n_BroadcastConditionVariable(g_qne);
        n_UnlockMutex(g_qm);
    }
    return NULL;
}
static void *consumer(void *a) {
    (void)a; long sum = 0;
    for (;;) {
        n_LockMutex(g_qm);
        while (!g_q.n && !g_q.done) n_WaitConditionVariable(g_qne, g_qm);
        if (!g_q.n && g_q.done) { g_q.sum += sum; n_UnlockMutex(g_qm); return NULL; }
        sum += g_q.buf[g_q.head]; g_q.head = (g_q.head + 1) % QCAP; g_q.n--;
        n_SignalConditionVariable(g_qnf);
        n_UnlockMutex(g_qm);
    }
}
static void t_condvar(void) {
    g_test = "condvar queue";
    g_qm = g_obj[7]; g_qne = g_obj[8]; g_qnf = g_obj[9];
    n_InitializeMutex(g_qm, 0, 0); n_InitializeConditionVariable(g_qne); n_InitializeConditionVariable(g_qnf);
    memset(&g_q, 0, sizeof g_q);
    pthread_t p[PT], c[CT];
    for (int i = 0; i < CT; i++) c[i] = spawn(consumer, NULL);
    for (int i = 0; i < PT; i++) p[i] = spawn(producer, (void *)(intptr_t)(i * 1000000));
    for (int i = 0; i < PT; i++) pthread_join(p[i], 0);
    n_LockMutex(g_qm); g_q.done = 1; n_BroadcastConditionVariable(g_qne); n_UnlockMutex(g_qm);
    for (int i = 0; i < CT; i++) pthread_join(c[i], 0);
    long want = 0; for (int i = 0; i < PT; i++) want += (long)i * 1000000 * PER + (long)PER * (PER + 1) / 2;
    CHECK(g_q.sum == want, "sum %ld want %ld", g_q.sum, want);
    g_test = "condvar timed";
    n_LockMutex(g_qm);
    uint64_t t0 = mono_ns(); int r = n_TimedWaitConditionVariable(g_qne, g_qm, 20000000); uint64_t dt = mono_ns() - t0;
    CHECK(r == 0 && dt >= 19000000 && dt < 500000000, "timed wait r=%d %.1f ms", r, dt / 1e6);
    CHECK(*(int32_t *)(g_qm + 8) == 1 && *(uint8_t **)(g_qm + 0x10) == cur_thread() && *(uint32_t *)(g_qm + 0x18), "mutex held again after the timeout");
    CHECK(n_TimedWaitConditionVariable(g_qne, g_qm, 0) == 0 && *(int32_t *)(g_qm + 8) == 1, "timed wait 0");
    CHECK(n_TimedWaitConditionVariable(g_qne, g_qm, -5) == 0 && *(int32_t *)(g_qm + 8) == 1, "timed wait < 0");
    n_UnlockMutex(g_qm);
}

// ---------- semaphore ----------
static uint8_t *g_sem; static _Atomic int g_inside, g_maxinside, g_passed;
static void *sem_limit_worker(void *a) {
    (void)a;
    for (int i = 0; i < 20000; i++) {
        if (i % 3 == 0) n_AcquireSemaphore(g_sem);
        else if (i % 3 == 1) { while (!n_TryAcquireSemaphore(g_sem)) {} }
        else { while (!n_TimedAcquireSemaphore(g_sem, 1000000)) {} }
        int in = atomic_fetch_add(&g_inside, 1) + 1, mx = atomic_load(&g_maxinside);
        while (in > mx && !atomic_compare_exchange_weak(&g_maxinside, &mx, in)) {}
        atomic_fetch_sub(&g_inside, 1);
        n_ReleaseSemaphore(g_sem, 1);
    }
    return NULL;
}
static void *sem_waiter(void *a) { (void)a; n_AcquireSemaphore(g_sem); atomic_fetch_add(&g_passed, 1); return NULL; }
static uint8_t *g_pa, *g_pb;
enum { PINGS = 200000 };
static void *pinger(void *a) { (void)a; for (int i = 0; i < PINGS; i++) { n_AcquireSemaphore(g_pa); n_ReleaseSemaphore(g_pb, 1); } return NULL; }
static void *delayed_release(void *a) { msleep(10); n_ReleaseSemaphore(a, 1); return NULL; }
static void t_semaphore(void) {
    g_test = "semaphore limit";
    g_sem = g_obj[10]; n_InitializeSemaphore(g_sem, 3, 3);
    pthread_t t[12]; for (int i = 0; i < 12; i++) t[i] = spawn(sem_limit_worker, NULL);
    for (int i = 0; i < 12; i++) pthread_join(t[i], 0);
    CHECK(atomic_load(&g_maxinside) <= 3 && atomic_load(&g_maxinside) >= 1, "max inside %d", atomic_load(&g_maxinside));
    CHECK(*(int32_t *)(g_sem + 0x14) == 3, "count %d", *(int32_t *)(g_sem + 0x14));
    g_test = "semaphore release(n)";
    n_InitializeSemaphore(g_sem, 0, 8); atomic_store(&g_passed, 0);
    pthread_t w[8]; for (int i = 0; i < 8; i++) w[i] = spawn(sem_waiter, NULL);
    msleep(50); CHECK(atomic_load(&g_passed) == 0, "passed %d with count 0", atomic_load(&g_passed));
    CHECK(!n_TryAcquireSemaphore(g_sem), "try on 0");
    n_ReleaseSemaphore(g_sem, 5); msleep(100);
    CHECK(atomic_load(&g_passed) == 5 && *(int32_t *)(g_sem + 0x14) == 0, "release(5): passed %d count %d", atomic_load(&g_passed), *(int32_t *)(g_sem + 0x14));
    n_ReleaseSemaphore(g_sem, 3); for (int i = 0; i < 8; i++) pthread_join(w[i], 0);
    CHECK(atomic_load(&g_passed) == 8 && *(int32_t *)(g_sem + 0x14) == 0, "release(3): passed %d", atomic_load(&g_passed));
    g_test = "semaphore timed";
    uint64_t t0 = mono_ns(); int r = n_TimedAcquireSemaphore(g_sem, 30000000); uint64_t dt = mono_ns() - t0;
    CHECK(!r && dt >= 29000000 && dt < 500000000, "timeout r=%d %.1f ms", r, dt / 1e6);
    CHECK(!n_TimedAcquireSemaphore(g_sem, 0) && !n_TimedAcquireSemaphore(g_sem, -1), "timed 0 / <0 on count 0");
    pthread_t dr = spawn(delayed_release, g_sem);
    t0 = mono_ns(); r = n_TimedAcquireSemaphore(g_sem, 2000000000); dt = mono_ns() - t0; pthread_join(dr, 0);
    CHECK(r && dt < 1000000000, "released within the limit r=%d %.1f ms", r, dt / 1e6);
    g_test = "semaphore ping-pong (lost wake-ups)";
    g_pa = g_obj[11]; g_pb = g_obj[12]; n_InitializeSemaphore(g_pa, 0, 1); n_InitializeSemaphore(g_pb, 0, 1);
    pthread_t pp = spawn(pinger, NULL);
    for (int i = 0; i < PINGS; i++) { n_ReleaseSemaphore(g_pa, 1); n_AcquireSemaphore(g_pb); }
    pthread_join(pp, 0);
    CHECK(*(int32_t *)(g_pa + 0x14) == 0 && *(int32_t *)(g_pb + 0x14) == 0, "ping-pong counts");
}

// ---------- events ----------
static uint8_t *g_ev; static _Atomic int g_woke;
static void *ev_waiter(void *a) { (void)a; n_WaitEvent(g_ev); atomic_fetch_add(&g_woke, 1); return NULL; }
static uint8_t *g_ea, *g_eb;
static void *ev_pinger(void *a) { (void)a; for (int i = 0; i < PINGS; i++) { n_WaitEvent(g_ea); n_SignalEvent(g_eb); } return NULL; }
static void *ev_timed_pinger(void *a) { (void)a; for (int i = 0; i < PINGS / 4; i++) { while (!n_TimedWaitEvent(g_ea, 500000)) {} n_SignalEvent(g_eb); } return NULL; }
static void t_events(void) {
    enum { W = 6 };
    g_test = "auto-clear event: one waiter per signal";
    g_ev = g_obj[13]; n_InitializeEvent(g_ev, 0, 1); atomic_store(&g_woke, 0);
    pthread_t w[W]; for (int i = 0; i < W; i++) w[i] = spawn(ev_waiter, NULL);
    msleep(50); CHECK(atomic_load(&g_woke) == 0, "woke %d before a signal", atomic_load(&g_woke));
    for (int k = 1; k <= W; k++) {
        n_SignalEvent(g_ev); msleep(60);
        CHECK(atomic_load(&g_woke) == k, "after signal %d: %d woke", k, atomic_load(&g_woke));
        CHECK(g_ev[0x10] == 0, "auto-clear left signaled=%d", g_ev[0x10]);
    }
    for (int i = 0; i < W; i++) pthread_join(w[i], 0);
    n_SignalEvent(g_ev); CHECK(g_ev[0x10] == 1, "signal with no waiter stays set");
    n_SignalEvent(g_ev); CHECK(n_TryWaitEvent(g_ev) == 1 && g_ev[0x10] == 0 && n_TryWaitEvent(g_ev) == 0, "trywait consumes once");
    g_test = "manual-clear event: broadcast, stays set, generation counter";
    n_InitializeEvent(g_ev, 0, 0); atomic_store(&g_woke, 0);
    for (int i = 0; i < W; i++) w[i] = spawn(ev_waiter, NULL);
    msleep(50); CHECK(atomic_load(&g_woke) == 0, "woke %d early", atomic_load(&g_woke));
    n_SignalEvent(g_ev); n_ClearEvent(g_ev);   // cleared before any waiter ran: the counter still lets every waiter out
    for (int i = 0; i < W; i++) pthread_join(w[i], 0);
    CHECK(atomic_load(&g_woke) == W && g_ev[0x10] == 0 && ld64u(g_ev + 0x14) == 1, "woke %d signaled %d counter %llu", atomic_load(&g_woke), g_ev[0x10], (unsigned long long)ld64u(g_ev + 0x14));
    n_SignalEvent(g_ev); n_SignalEvent(g_ev);
    CHECK(ld64u(g_ev + 0x14) == 2, "a second signal while set does not count");
    CHECK(n_TryWaitEvent(g_ev) == 1 && n_TryWaitEvent(g_ev) == 1 && g_ev[0x10] == 1, "manual: try wait does not clear");
    n_WaitEvent(g_ev); CHECK(n_TimedWaitEvent(g_ev, 0) == 1, "manual: set event passes");
    g_test = "timed / try waits";
    n_InitializeEvent(g_ev, 0, 1);
    uint64_t t0 = mono_ns(); int r = n_TimedWaitEvent(g_ev, 25000000); uint64_t dt = mono_ns() - t0;
    CHECK(!r && dt >= 24000000 && dt < 500000000, "timeout r=%d %.1f ms", r, dt / 1e6);
    CHECK(!n_TimedWaitEvent(g_ev, 0) && !n_TimedWaitEvent(g_ev, -1), "timed 0 / < 0 on a clear event");
    n_SignalEvent(g_ev); CHECK(n_TimedWaitEvent(g_ev, 0) == 1 && g_ev[0x10] == 0, "timed 0 consumes a set auto-clear event");
    g_test = "event ping-pong (lost wake-ups)";
    g_ea = g_obj[14]; g_eb = g_obj[15]; n_InitializeEvent(g_ea, 0, 1); n_InitializeEvent(g_eb, 0, 1);
    pthread_t pp = spawn(ev_pinger, NULL);
    for (int i = 0; i < PINGS; i++) { n_SignalEvent(g_ea); n_WaitEvent(g_eb); }
    pthread_join(pp, 0);
    pp = spawn(ev_timed_pinger, NULL);
    for (int i = 0; i < PINGS / 4; i++) { n_SignalEvent(g_ea); while (!n_TimedWaitEvent(g_eb, 300000)) {} }
    pthread_join(pp, 0);
    CHECK(g_ea[0x10] == 0 && g_eb[0x10] == 0, "ping-pong left signaled %d %d", g_ea[0x10], g_eb[0x10]);
}

// ---------- reader-writer lock ----------
static uint8_t *g_rw; static _Atomic int g_readers, g_writers, g_rw_bad; static long g_rw_val;
static void *rw_reader(void *a) {
    (void)a;
    for (int i = 0; i < 30000; i++) {
        n_AcquireReadLock(g_rw);
        atomic_fetch_add(&g_readers, 1); if (atomic_load(&g_writers)) g_rw_bad++;
        volatile long v = g_rw_val; (void)v;
        atomic_fetch_sub(&g_readers, 1);
        n_ReleaseReadLock(g_rw);
    }
    return NULL;
}
static void *rw_writer(void *a) {
    (void)a;
    for (int i = 0; i < 10000; i++) {
        n_AcquireWriteLock(g_rw);
        if (i % 7 == 0) { n_AcquireWriteLock(g_rw); n_AcquireReadLock(g_rw); }   // owner nesting and a read lock inside the write lock
        if (atomic_fetch_add(&g_writers, 1) || atomic_load(&g_readers)) g_rw_bad++;
        g_rw_val++;
        atomic_fetch_sub(&g_writers, 1);
        if (i % 7 == 0) { n_ReleaseReadLock(g_rw); n_ReleaseWriteLock(g_rw); }
        n_ReleaseWriteLock(g_rw);
    }
    return NULL;
}
static void t_rwlock(void) {
    g_test = "rw lock";
    g_rw = g_obj[4]; n_InitializeReaderWriterLock(g_rw);
    pthread_t t[8]; for (int i = 0; i < 6; i++) t[i] = spawn(rw_reader, NULL); for (int i = 6; i < 8; i++) t[i] = spawn(rw_writer, NULL);
    for (int i = 0; i < 8; i++) pthread_join(t[i], 0);
    CHECK(!g_rw_bad && g_rw_val == 20000, "bad %d val %ld", g_rw_bad, g_rw_val);
    CHECK(*(uint32_t *)g_rw == 0 && *(uint32_t *)(g_rw + 4) == 0 && *(uint32_t *)(g_rw + 8) == 0 && *(void **)(g_rw + 0x18) == NULL, "rw left %#x %#x %#x", *(uint32_t *)g_rw, *(uint32_t *)(g_rw + 4), *(uint32_t *)(g_rw + 8));
}

// ---------- [6.1] the job-queue herd ----------
enum { HERD_W = 4, HERD_UNITS = 30000 };
static uint8_t *g_hs; static _Atomic int g_htaken, g_hstop;
static void *herd_worker(void *a) {
    (void)a;
    for (;;) {
        n_AcquireSemaphore(g_hs);
        if (atomic_load(&g_hstop)) return NULL;
        atomic_fetch_add(&g_htaken, 1);
    }
}
static uint64_t sc_sum(int k) { uint64_t v = 0; for (int i = 0; i < 16; i++) v += atomic_load(&dm_sc[i].k[k]); return v; }
static void t_herd(void) {
    g_test = g_wake ? "herd (DM_NATIVE_OS_WAKE=1: wake min(n, waiters))" : "herd (WAKE=0: the SDK's broadcast)";
    g_hs = g_obj[9]; n_InitializeSemaphore(g_hs, 0, 0x7fffffff); atomic_store(&g_htaken, 0); atomic_store(&g_hstop, 0);
    pthread_t w[HERD_W]; for (int i = 0; i < HERD_W; i++) w[i] = spawn(herd_worker, NULL);
    msleep(30);
    const uint64_t wake0 = sc_sum(SC_SEM_WAKE), sp0 = sc_sum(SC_SEM_SPURIOUS), sl0 = sc_sum(SC_SEM_SLEEP);
    int released = 0;
    for (int i = 0; released < HERD_UNITS; i++) {
        const int n = i % 7 == 0 ? 3 : i % 5 == 0 ? 2 : 1;
        n_ReleaseSemaphore(g_hs, n); released += n;
        if (i % 64 == 0) { while (atomic_load(&g_htaken) + 16 < released) { struct timespec ts = {0, 20000}; nanosleep(&ts, 0); } }   // let the sleepers sleep now and then
    }
    for (int i = 0; i < 4000 && atomic_load(&g_htaken) < released; i++) msleep(1);
    CHECK(atomic_load(&g_htaken) == released && *(int32_t *)(g_hs + 0x14) == 0, "taken %d of %d, count %d", atomic_load(&g_htaken), released, *(int32_t *)(g_hs + 0x14));
    const uint64_t wakes = sc_sum(SC_SEM_WAKE) - wake0, spur = sc_sum(SC_SEM_SPURIOUS) - sp0, sleeps = sc_sum(SC_SEM_SLEEP) - sl0;
    if (g_wake) CHECK(wakes <= (uint64_t)released, "threads woken %llu > units released %d", (unsigned long long)wakes, released);
    LOG("%s: %d units, %llu sleeps, threads asked to wake %llu, woken to a count of 0 %llu", g_test, released, (unsigned long long)sleeps, (unsigned long long)wakes, (unsigned long long)spur);
    atomic_store(&g_hstop, 1); n_ReleaseSemaphore(g_hs, HERD_W);
    for (int i = 0; i < HERD_W; i++) pthread_join(w[i], 0);
    CHECK(*(uint32_t *)(g_hs + 0x24) == 0, "waiters word %u after the herd", *(uint32_t *)(g_hs + 0x24));
}

// [6.1] the job-queue pattern, timed: 3 workers (the game's job workers) on one semaphore, each unit `work_us` of spinning; a round =
// the producer releases `units` (one Release(units) or `units` x Release(1)), waits until all are taken and done, then idles 300 us (the
// workers fall asleep). Reported: the round's wall time (the critical path: release -> every unit done), process CPU, sleeps, wakes.
static _Atomic int g_bdone, g_bstop; static int g_bwork_us;
static void spin_us(int us) { const uint64_t t = mono_ns() + (uint64_t)us * 1000; while (mono_ns() < t) {} }
static void *bench_worker(void *a) { (void)a; for (;;) { n_AcquireSemaphore(g_hs); if (atomic_load(&g_bstop)) return NULL; spin_us(g_bwork_us); atomic_fetch_add(&g_bdone, 1); } }
static double herd_bench(int units, int one_call, int work_us, int rounds, double *cpu_out, double *sleeps_out) {
    g_hs = g_obj[9]; n_InitializeSemaphore(g_hs, 0, 0x7fffffff); atomic_store(&g_bdone, 0); atomic_store(&g_bstop, 0); g_bwork_us = work_us;
    pthread_t w[3]; for (int i = 0; i < 3; i++) w[i] = spawn(bench_worker, NULL);
    msleep(5);
    const uint64_t sl0 = sc_sum(SC_SEM_SLEEP);
    struct timespec c0, c1; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c0);
    uint64_t wall = 0; int done = 0;
    for (int r = 0; r < rounds; r++) {
        const uint64_t t0 = mono_ns();
        if (one_call) n_ReleaseSemaphore(g_hs, units); else for (int i = 0; i < units; i++) n_ReleaseSemaphore(g_hs, 1);
        done += units; while (atomic_load(&g_bdone) < done) {}
        wall += mono_ns() - t0;
        msleep(0); { struct timespec ts = {0, 300000}; nanosleep(&ts, 0); }   // the workers fall asleep
    }
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c1);
    *cpu_out = ((double)(c1.tv_sec - c0.tv_sec) * 1e6 + (double)(c1.tv_nsec - c0.tv_nsec) / 1e3) / rounds;
    *sleeps_out = (double)(sc_sum(SC_SEM_SLEEP) - sl0) / rounds;
    atomic_store(&g_bstop, 1); n_ReleaseSemaphore(g_hs, 3);
    for (int i = 0; i < 3; i++) pthread_join(w[i], 0);
    return wall / 1e3 / rounds;
}
static int dcmp(const void *a, const void *b) { const double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static void t_bench(void) {
    if (!getenv("NOS_BENCH")) return;
    const int save_wake = g_wake;
    static const int pat[][3] = {{1, 1, 20}, {6, 0, 20}, {6, 1, 20}, {12, 0, 5}, {24, 0, 2}, {2, 0, 100}};
    enum { REP = 7 };
    for (int p = 0; p < 6; p++) {
        double rt[2][REP], cpu[2][REP], sl[2][REP];
        for (int r = 0; r < REP; r++) for (int m = 0; m < 2; m++) { g_wake = m; rt[m][r] = herd_bench(pat[p][0], pat[p][1], pat[p][2], 400, &cpu[m][r], &sl[m][r]); }
        char b[400]; int o = 0;
        for (int m = 0; m < 2; m++) { qsort(rt[m], REP, sizeof(double), dcmp); qsort(cpu[m], REP, sizeof(double), dcmp); qsort(sl[m], REP, sizeof(double), dcmp);
            o += snprintf(b + o, sizeof b - o, " | WAKE=%d: round %.1f us (%.1f..%.1f), CPU %.0f us, sleeps %.2f", m, rt[m][REP / 2], rt[m][0], rt[m][REP - 1], cpu[m][REP / 2], sl[m][REP / 2]); }
        LOG("bench %d units %s, %d us each (ideal %d us)%s", pat[p][0], pat[p][1] ? "in one release" : "one release each", pat[p][2], pat[p][2] * ((pat[p][0] + 2) / 3), b);
    }
    g_wake = save_wake;
}

static void t_default(void) {
    g_test = "DM_NATIVE_OS default / 0 / families";
    unsetenv("DM_NATIVE_OS"); g_init = -1;
    CHECK(dm_nativeos_lookup("_ZN2nn2os9LockMutexEPNS0_9MutexTypeE") == (void *)n_LockMutex, "unset: on by default");
    setenv("DM_NATIVE_OS", "0", 1); g_init = -1;
    CHECK(!dm_nativeos_lookup("_ZN2nn2os9LockMutexEPNS0_9MutexTypeE") && !dm_nativeos_lookup("_ZN2nn2os11SignalEventEPNS0_9EventTypeE"), "0: off");
    setenv("DM_NATIVE_OS", "sem,event", 1); g_init = -1;
    CHECK(!dm_nativeos_lookup("_ZN2nn2os9LockMutexEPNS0_9MutexTypeE") && dm_nativeos_lookup("_ZN2nn2os11SignalEventEPNS0_9EventTypeE") == (void *)n_SignalEvent, "sem,event");
    setenv("DM_NATIVE_OS_FAST", "0", 1); setenv("DM_NATIVE_OS_WAKE", "0", 1); g_init = -1; dm_nativeos_lookup("x"); CHECK(!g_fast && !g_wake, "DM_NATIVE_OS_FAST=0 / _WAKE=0");
    unsetenv("DM_NATIVE_OS_FAST"); unsetenv("DM_NATIVE_OS_WAKE"); g_init = -1; dm_nativeos_lookup("x"); CHECK(g_fast && !g_wake, "DM_NATIVE_OS_FAST default 1, _WAKE default 0");
    setenv("DM_NATIVE_OS_WAKE", "1", 1); g_init = -1; dm_nativeos_lookup("x"); CHECK(g_wake, "DM_NATIVE_OS_WAKE=1"); unsetenv("DM_NATIVE_OS_WAKE");
    setenv("DM_NATIVE_OS", "1", 1); g_init = -1; dm_nativeos_lookup("x");
}

static void t_detclock(void) {
    g_test = "det clock timeouts";
    g_det = 1;
    uint8_t *s = g_obj[10]; n_InitializeSemaphore(s, 0, 1);
    uint64_t t0 = mono_ns(); int r = n_TimedAcquireSemaphore(s, 20000000); uint64_t dt = mono_ns() - t0;
    CHECK(!r && dt >= 19000000 && dt < 500000000, "det timeout r=%d %.1f ms", r, dt / 1e6);
    pthread_t dr = spawn(delayed_release, s);
    r = n_TimedAcquireSemaphore(s, 2000000000); pthread_join(dr, 0);
    CHECK(r, "det: released within the limit");
    g_det = 0;
}

int main(void) {
    signal(SIGALRM, on_alarm); alarm(180);
    pthread_key_create(&g_keytlr, NULL); thr_setup();
    setenv("DM_SVC_CENSUS", "1", 1);   // [6.1] the counters on
    t_default();
    t_bench();   // NOS_BENCH=1: the job-queue timings of the three wake policies
    CHECK(dm_nativeos_lookup("_ZN2nn2os9LockMutexEPNS0_9MutexTypeE") == (void *)n_LockMutex, "lookup");
    CHECK(!dm_nativeos_lookup("_ZN2nn2os11SleepThreadENS_8TimeSpanE"), "SleepThread is not replaced");
    for (int pass = 0; pass < 2; pass++) {   // [6.1] DM_NATIVE_OS_WAKE=1, then the SDK's wakes (0)
        g_wake = !pass; LOG("pass DM_NATIVE_OS_WAKE=%d", g_wake);
        g_counter = 0; memset(&g_q, 0, sizeof g_q); atomic_store(&g_maxinside, 0); atomic_store(&g_rw_bad, 0); g_rw_val = 0;
        t_layout(); t_mutex(); t_condvar(); t_semaphore(); t_events(); t_rwlock(); t_herd(); t_detclock();
    }
    g_test = "wait begin/end balance";
    CHECK(g_begin == g_end && g_inwait == 0, "begin %ld end %ld", (long)g_begin, (long)g_end);
    LOG("%s: %d failures; %ld futex sleeps (mutex %llu cv %llu sem %llu event %llu rw %llu/%llu)", g_fail ? "FAIL" : "ok", g_fail, (long)g_begin,
        (unsigned long long)g_n_sleep[NW_MUTEX], (unsigned long long)g_n_sleep[NW_CV], (unsigned long long)g_n_sleep[NW_SEM], (unsigned long long)g_n_sleep[NW_EVENT],
        (unsigned long long)g_n_sleep[NW_RW_READ], (unsigned long long)g_n_sleep[NW_RW_WRITE]);
    return g_fail != 0;
}
