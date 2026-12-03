// Horizon 内核的线程与同步 SVC，原生实现：每个客体线程 = 一个宿主 pthread，跑在 SDK 给的客体栈上。
// SDK 的 nn::os 原样运行，只把它下面的「内核」换成宿主：
//   线程   0x08 CreateThread 0x09 StartThread 0x0A ExitThread 0x0B SleepThread 0x0C/0x0D 优先级 0x0E/0x0F 核掩码
//          0x10 GetCurrentProcessorNumber 0x25 GetThreadId 0x19 CancelSynchronization
//   锁     0x1A ArbitrateLock 0x1B ArbitrateUnlock（标签字 = 持有者句柄 | 0x40000000 有等待者）
//   条件   0x1C WaitProcessWideKeyAtomic 0x1D SignalProcessWideKey
//   地址   0x34 WaitForAddress 0x35 SignalToAddress
//   事件   0x45 CreateEvent 0x11 SignalEvent 0x12 ClearEvent 0x17 ResetSignal 0x18 WaitSynchronization 0x16 CloseHandle
// 语义按公开 Horizon 内核行为（Atmosphère mesosphère 的 KConditionVariable / KAddressArbiter / KSynchronization）。
// 所有等待挂在一把全局锁 G 上，每线程一个条件变量；先求正确，性能后量。
// Thread and synchronization SVCs of the Horizon kernel, implemented natively: each guest thread = one host pthread, running on the guest stack given by the SDK.
// [DOOM] Portions (DM_GAME_DOOM paths: same-core wake handoffs, native HLE waits, ideal core / affinity rules, WaitForAddress type 3,
// SignalToAddress type 2 count <= 0, per-object synchronization wakes, yield back-off and progress detection, precise sleeps, spin
// waits, service SystemEvent binding lifetimes, free thread count) ported from nxnative (https://github.com/seedds/nxnative)
// dm/host/hle_thread.c, Copyright (c) 2026 seedds, MIT License. Adapted for Android: no QoS classes / mach thread ports needed.
// The SDK's nn::os runs as is; only the "kernel" underneath it is replaced by the host:
//   Threads    0x08 CreateThread 0x09 StartThread 0x0A ExitThread 0x0B SleepThread 0x0C/0x0D priority 0x0E/0x0F core mask
//              0x10 GetCurrentProcessorNumber 0x25 GetThreadId 0x19 CancelSynchronization
//   Locks      0x1A ArbitrateLock 0x1B ArbitrateUnlock (tag word = owner handle | 0x40000000 has waiters)
//   Condition  0x1C WaitProcessWideKeyAtomic 0x1D SignalProcessWideKey
//   Address    0x34 WaitForAddress 0x35 SignalToAddress
//   Events     0x45 CreateEvent 0x11 SignalEvent 0x12 ClearEvent 0x17 ResetSignal 0x18 WaitSynchronization 0x16 CloseHandle
// Semantics follow the public Horizon kernel behavior (KConditionVariable / KAddressArbiter / KSynchronization of Atmosphère mesosphère).
// All waits hang on one global lock G, with one condition variable per thread; correctness first, performance to be measured later.
#include <stdatomic.h>
#include "dm.h"
#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <time.h>
#include <mach/mach.h>
#include <pthread/qos.h>
#include <dlfcn.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#if defined(DM_GAME_ETERNAL) && defined(__linux__)
#include <fcntl.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <linux/futex.h>
#if defined(__aarch64__)   // [Р1 2.12] its signal context is aarch64's: an x86-64 host test (etr_hangwatch_test) builds without it
#define DM_CS2 1   // [ETERNAL] preemptive core scheduling (DM_CORE_SCHED=2) needs futexes and tgkill
#include "dm_uctx.h"
#endif
#endif
#include "hle_thread_name.h"   // [0.5 27.11] the host name of a guest thread

#define R_TIMEOUT     0xEA01u   // 内核模块 1，描述 117 | Kernel module 1, description 117
#define R_CANCELLED   0xEC01u   // 118
#define R_BAD_HANDLE  0xE401u   // 114
#define R_BAD_STATE   0xFA01u   // 125
#define R_OUT_OF_RES  0xCE01u   // 103
#define WAITERS_BIT   0x40000000u
#ifdef DM_GAME_DOOM
#define THR_NAME_OFF  0x1a8   // SDK 6.4: ThreadType name pointer (nn::os::GetThreadNamePointer, sdk+0x31b260: ldr x0, [x0, #0x1a8])
#else
#define THR_NAME_OFF  0x1a0   // SDK 11.4.3
#endif
#define H_CUR_THREAD  0xFFFF8000u

enum { O_FREE, O_THREAD, O_EVENT_R, O_EVENT_W };
typedef struct event { int signaled; int refs; } event_t;
typedef struct thr {
    uint32_t handle; uint64_t id;
    uint64_t entry, arg, stack_top; int prio, core; uint64_t mask;
    uint64_t host_sp;          // [DOOM] sp of the host pthread stack when thread_main entered the guest (0 = none, e.g. the main thread): thread_exit runs there
    uint64_t own_stack;        // [ETERNAL 1.1 27.11] DM_VK_NATIVE_DIRECT=1: runs on its pthread stack (the game's stack + 1 MiB); the game's stack size, ~0 = not known
    _Atomic int vcore, vlast;  // [ETERNAL] emulated current core while running (-1 blocked / not started) and the last one (vcore_enter);
                               // [6.1 3.12] atomic: dm_nos_wait_begin / _end move it without G (DM_NATIVE_OS_FAST)
    uint64_t tp;               // [ETERNAL] host thread pointer (tpidr_el0) of the guest thread, for the job trace
    _Atomic int preempt; int core_wait; uint64_t core_want_ns;   // [ETERNAL] core scheduler: asked to give its core up / waiting for one since
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] DM_CORE_SCHED=2 (preemptive): nocore = runs without a core (taken while blocked in host code), pk = signal-handler
    // park state (PK_*), hdepth = SVC nesting (host code), sig_defer = the last signal found it in host code; core_park = its core
    // wait is a parked signal handler (futex on pk) rather than core_request's condition wait; sig_gap = resend interval in slices
    _Atomic int nocore, pk, hdepth, sig_defer; int core_park, sig_gap; uint64_t sig_ns, own_ns, steal_ns;
    uint32_t preempt_by;       // the waiter whose request set preempt (DM_CORE_SCHED=2)
#endif
    uint64_t born_ns, exit_ns; uint32_t born_tick, exit_tick;   // 建立 / 退出的时刻与当时的游戏拍（现场导出用：作业工人是不是在卡住前退的） | Time of creation / exit and the game tick at that time (for the state dump: did the job worker exit before the stall)
    int started, exited, cancel;
    pthread_t pt; pthread_cond_t cv;
    // 当前等待：kind 0=无 1=锁 2=条件 3=地址 4=同步对象
    // Current wait: kind 0=none 1=lock 2=condition 3=address 4=synchronization object
    int wkind, woke; uint64_t waddr, wkey; uint32_t wtag; int64_t wres;
    // 自旋中：block_inner 放开 G 轮询 woke 的那段（持 G 置位、清零）。wake 见到它就不发信号
    // Spinning: the stretch where block_inner polls woke with G released (set and cleared under G). wake sends no signal then
    int spinning;
    uint64_t wseq;             // 登记等待的先后序号：同优先级先到先醒（与 Horizon 内核 KThread 等待树同序） | Sequence number of wait registration: at equal priority first come, first woken (same order as the Horizon kernel's KThread wait tree)
    struct thr *next;          // 等待链 | Wait chain
    struct thr *all;           // 全部线程链（现场导出用） | All-threads chain (for the state dump)
    int last_svc; uint64_t last_lr;
    int closed;                // 句柄已关：与 exited 同时成立才释放对象（Horizon：线程对象随最后一个引用消失） | Handle closed: the object is freed only when this holds together with exited (Horizon: the thread object goes away with the last reference)
    uint64_t nsvc;             // SVC 次数（现场导出用） | SVC count (for the state dump)
    mach_port_t mport;         // 宿主线程端口（取 CPU 时间） | Host thread port (to get CPU time)
    uint32_t qos;
    // [DOOM] scheduler state (nxnative hle_thread.c): see "Same-core wake handoffs" in nxnative docs/reference/threads.md
    _Atomic int sleeping;      // inside SleepThread's timed sleep / a yield back-off sleep (not runnable for a handoff)
    int yield_pending;         // this caller made a higher-priority thread pinned to its core runnable: hand off before returning to guest code
    _Atomic uint64_t hand_epoch;   // this thread's current handoff; threads it makes runnable belong to it until its next thread SVC returns
    struct { struct thr *by; uint64_t epoch; } hand[4]; int nhand;   // the handoffs this thread was made runnable for, until it blocks
    _Atomic int native_wait;   // nesting depth of a blocking native HLE wait (G held; [6.1] a DM_NATIVE_OS_FAST nn::os sleep: without G)
    _Atomic int nw_kind; _Atomic uint64_t nw_obj, nw_lr, nw_ns;   // [ETERNAL] DM_NATIVE_OS futex wait (hle_nativeos.c): kind, object, guest caller,
                               // since ([6.1] the owner writes them without G: the dumps read a consistent-enough copy)
    uint64_t tlw_t0;           // [Р7 2.12] the same wait's start on the timeline's clock (0 = the timeline is off)
    int host_owned;            // a guest thread the host created itself (dm_guest_thread_spawn): not one of the game's threads
    const uint32_t *whs; int whn;   // WaitSynchronization's handle array while waiting there: a signal wakes only waiters holding the object
    uint64_t nyield, nbackoff, yrun_svc, yrun_t0, yrun_sig, yrun_sig2;   // yields, back-off sleeps, current run of yields (thr_yield)
    uint64_t nspin, srun_svc, srun_t0, spin_ret;   // spin-wait passes and the current spin wait (dm_spin_wait)
    char comm[16];             // [0.5 27.11] the host name it got (thr_self_name; the owning thread alone writes it)
#ifdef DM_GAME_ETERNAL
    // [Р1 2.12] the hang watch (hle_hangwatch.c, dm_thread_hang_report): when the current G wait began and its timeout (ns, < 0 none),
    // and the thread's own last sync operations (sync_log, under G): a long-blocked thread's ops leave the global ring in ~1 s
    uint64_t wsince_ns; int64_t wto_ns;
    struct { uint64_t ns, a, b; uint32_t v; int32_t r; char op; } hops[16]; uint32_t nhops;
#endif
} thr_t;
static thr_t *g_all;

static pthread_mutex_t G = PTHREAD_MUTEX_INITIALIZER;
// [ETERNAL] who holds G (host tid and source line, set after locking, cleared before unlocking / a condition wait): a hang dump
// with a guest thread stuck in pthread_mutex_lock(&G) names the holder (29.10: a job worker stuck in ArbitrateUnlock's lock)
static _Atomic int g_G_tid, g_G_line; static _Atomic uint64_t g_G_since;
// [6.1 3.12] DM_SVC_CENSUS=1 (hle_svc_census.c prints it with dm_thread_g_census): G by source line - taken, taken after waiting (a
// first trylock failed), the wait, the time held. Written while holding G (plain); off: one relaxed load a lock and an unlock
enum { GL_N = 4096 };
static struct { uint64_t n, cont, wait_ns, hold_ns; } g_gl[GL_N];
static uint64_t g_gl_wait_max;
static _Atomic int g_gstat = -1;
static inline int gstat_on(void) {
    int v = atomic_load_explicit(&g_gstat, memory_order_relaxed);
    if (__builtin_expect(v < 0, 0)) { const char *e = getenv("DM_SVC_CENSUS"); v = e && *e && *e != '0'; atomic_store(&g_gstat, v); }
    return v;
}
static inline void G_took(int line) {
    const uint64_t t = now_ns();
    atomic_store(&g_G_tid, (int)gettid()); atomic_store(&g_G_line, line); atomic_store(&g_G_since, t);
    if (gstat_on()) g_gl[line & (GL_N - 1)].n++;
}
static inline void G_left(void) {
    if (gstat_on()) g_gl[atomic_load(&g_G_line) & (GL_N - 1)].hold_ns += now_ns() - atomic_load(&g_G_since);
    atomic_store(&g_G_tid, 0);
}
static void G_wait(int line) {   // the first trylock failed: G is held by another thread
    if (!gstat_on()) { pthread_mutex_lock(&G); return; }
    const uint64_t t0 = now_ns(); pthread_mutex_lock(&G); const uint64_t w = now_ns() - t0;
    g_gl[line & (GL_N - 1)].cont++; g_gl[line & (GL_N - 1)].wait_ns += w; if (w > g_gl_wait_max) g_gl_wait_max = w;
}
#define G_LOCK() do { if (pthread_mutex_trylock(&G)) G_wait(__LINE__); G_took(__LINE__); } while (0)
#define G_UNLOCK() do { G_left(); pthread_mutex_unlock(&G); } while (0)
#define MAX_H 4096
static struct { int type; void *obj; } g_h[MAX_H];
static pthread_key_t g_keythr;
static uint64_t g_next_id = 0x51;
static thr_t *g_wait;          // 全部在等的线程（锁 / 条件 / 地址 / 同步） | All waiting threads (lock / condition / address / synchronization)

static uint32_t h_new(int type, void *obj) {     // 调用方持 G | Caller holds G
    for (int i = 1; i < MAX_H; i++) if (!g_h[i].type) { g_h[i].type = type; g_h[i].obj = obj; return 0x1000 + i; }
    die("句柄表满");
}
static void *h_peek(uint32_t h, int type) {      // 只查不报 | Lookup only, no report
    if (h == H_CUR_THREAD && type == O_THREAD) return pthread_getspecific(g_keythr);
    unsigned i = h - 0x1000;
    if (i == 0 || i >= MAX_H || g_h[i].type != type) return NULL;
    return g_h[i].obj;
}
static void *h_get(uint32_t h, int type) {       // 查不到即报（句柄错是真错误） | Reports if not found (a wrong handle is a real error)
    void *o = h_peek(h, type);
    if (!o) LOG("句柄无效 %#x（要类型 %d）", h, type);
    return o;
}
static thr_t *cur(void) {
    thr_t *t = pthread_getspecific(g_keythr);
    if (!t) die("非客体线程调用了线程 SVC");
    return t;
}
static void se_unbind(uint32_t wh);   // service SystemEvent bindings (bottom of the file); caller holds G

// ---------- [DOOM] Horizon's per-core priority ordering (nxnative hle_thread.c) ----------
// A woken higher-priority thread pinned to the caller's core runs until it blocks before the signalling thread continues
// (Mesosphere's scheduler). svc_thread waits for the guest threads its wakes made runnable (and those they make runnable in turn)
// to block, sleep, yield to any thread, exit or enter a native wait. Host pthreads otherwise run in parallel: cooperative boundaries
// at thread SVCs only, not an asynchronous per-core scheduler. Only DM_GAME_DOOM hands off; the helpers exist in every build.
void dm_thread_mark_host(void) { thr_t *t = pthread_getspecific(g_keythr); if (t) t->host_owned = 1; }
// Holding G. wake() clears wkind before the pthread resumes: it counts as runnable in that window
static int thr_runnable(const thr_t *t) { return !t->wkind && !t->sleeping && !t->native_wait; }
// Holding G. Whether t was made runnable for self's current handoff (by self, or by a thread that was) and has not blocked since
static int thr_in_handoff(const thr_t *t, const thr_t *self) {
    for (int i = 0; i < t->nhand; i++) if (t->hand[i].by == self && t->hand[i].epoch == self->hand_epoch) return 1;
    return 0;
}
static void hand_leave(thr_t *t) { t->nhand = 0; }   // holding G: t blocked, it no longer holds the threads whose handoff made it runnable
// A native HLE condition wait (a host pthread_cond_wait standing for a guest-visible wait) is a guest blocking boundary, like a
// kernel wait: call with 1 holding the HLE's own mutex before waiting, with 0 after it returns
void dm_thread_native_wait(int entering) {
    thr_t *t = pthread_getspecific(g_keythr);
    if (!t) return;
    G_LOCK();
    if (entering) { t->native_wait++; hand_leave(t); }
    else { if (!t->native_wait) die("unbalanced native HLE wait"); t->native_wait--; }
    G_UNLOCK();
}
// Wait until no higher-priority thread pinned to the caller's core that this handoff made runnable is still runnable
// (all = every runnable higher-priority peer of the core). Returns 1 if it waited
int dm_yield_to_core_peers(int all) {
    thr_t *self = pthread_getspecific(g_keythr); if (!self) return 0;
    uint64_t bit = 1ull << (self->core & 63); int waited = 0;
    for (;;) {
        int busy = 0;
        G_LOCK();
        for (thr_t *t = g_all; t && !busy; t = t->all)
            if (t != self && t->started && !t->exited && !t->host_owned && t->mask == bit && t->prio < self->prio && thr_runnable(t) && (all || thr_in_handoff(t, self))) busy = 1;
        G_UNLOCK();
        if (!busy) return waited;
        { struct timespec ts = {0, 50000}; nanosleep(&ts, 0); } waited = 1;
    }
}
// Take a host lock that an HLE call holds while it runs guest code: a guest thread waiting for it is in a native wait (blocked, as on
// the guest-visible lock the SDK would use), so a same-core handoff does not wait for it
void dm_host_lock(pthread_mutex_t *m) {
    if (!pthread_mutex_trylock(m)) return;
    dm_thread_native_wait(1);
    pthread_mutex_lock(m);
    dm_thread_native_wait(0);
}

// ---------- 等待原语（持 G 调用）----------
// ---------- Wait primitives (called holding G) ----------
static void wait_unlink(thr_t *t) {
    for (thr_t **p = &g_wait; *p; p = &(*p)->next) if (*p == t) { *p = t->next; break; }
    t->next = NULL;
}
// 按内核顺序挑等待者：优先级数值小者优先，同优先级先登记者优先（持 G）。kind 1 按锁地址、2 按条件键、3 按地址匹配
// Pick a waiter in kernel order: numerically lower priority first, at equal priority the earlier registered first (holding G). kind 1 matches by lock address, 2 by condition key, 3 by address
static uint64_t g_wseq;
static thr_t *pick(int kind, uint64_t a) {
    thr_t *b = NULL;
    for (thr_t *t = g_wait; t; t = t->next) {
        if (t->wkind != kind || (kind == 2 ? t->wkey : t->waddr) != a) continue;
        if (!b || t->prio < b->prio || (t->prio == b->prio && t->wseq < b->wseq)) b = t;
    }
    return b;
}
// 目标在自旋时不发信号：它见到 woke 就持 G 返回，不进条件等待；安卓 bionic 的 pthread_cond_signal 不论有没有人在等都做一次
// futex 唤醒系统调用。计数给帧 TSV（@wakes、@wake_skips）
// No signal when the target is spinning: it returns under G once it sees woke and never enters the condition wait. Android
// bionic's pthread_cond_signal makes a futex wake system call whether or not anyone waits. The counts go to the frame TSV
// (@wakes, @wake_skips)
static uint64_t g_wakes, g_wake_skips;
// Holding G. Starting or waking t makes it runnable: it joins the waker's current handoff and those the waker is part of
static void note_runnable(thr_t *t) {
#ifdef DM_GAME_DOOM
    thr_t *self = pthread_getspecific(g_keythr);
    t->nhand = 0;
    if (!self || self == t || t->host_owned) return;
    t->hand[t->nhand].by = self; t->hand[t->nhand++].epoch = self->hand_epoch;
    for (int i = 0; i < self->nhand && t->nhand < 4; i++)
        if (self->hand[i].by != t && self->hand[i].by->hand_epoch == self->hand[i].epoch) t->hand[t->nhand++] = self->hand[i];   // only handoffs still in progress
    // [perf4, from the DOOM 2016 port 29.10] DM_HANDOFF_PINNED=1 (default): only a waker pinned to that single core yields. Horizon would
    // migrate a waker whose mask allows other cores instead of letting it wait for the woken thread (DOOM: heavy scenes 33 -> 35 fps)
    static int pinned_only = -1; if (pinned_only < 0) { const char *e = getenv("DM_HANDOFF_PINNED"); pinned_only = e ? (atoi(e) ? 1 : 0) : 1; }
    if (t->prio < self->prio && t->mask == 1ull << (self->core & 63) && (!pinned_only || self->mask == 1ull << (self->core & 63))) self->yield_pending = 1;
#else
    (void)t;
#endif
}
void dm_hle_wake_counts(uint64_t *wakes, uint64_t *skips) { *wakes = __atomic_load_n(&g_wakes, __ATOMIC_RELAXED); *skips = __atomic_load_n(&g_wake_skips, __ATOMIC_RELAXED); }
// [ETERNAL] Sync history (30.10, the shell-load hang: the load screen thread waited in AcquireSemaphore with count 0, every job
// worker asleep): a ring of the lock / condition-variable / wake operations, written under G; svc_thread_dump prints the
// entries for the addresses the blocked threads wait on. DM_SYNC_LOG=0 turns it off.
typedef struct { uint64_t ns, a, b; uint32_t tid, v; int32_t r; char op; } sync_ev_t;
#define SYNC_RING 1048576   // ~1 s of a level's lock / cv traffic (1.2M ops over a 2-minute run filled 64K in ~60 ms)
static sync_ev_t g_sync[SYNC_RING]; static uint64_t g_sync_n; static int g_sync_on = -1;
static void sync_log(char op, uint64_t a, uint64_t b, uint32_t v, int32_t r);
static void wake(thr_t *t, int64_t res) {
    sync_log('K', t->wkind == 2 ? t->wkey : t->waddr, (uint64_t)t->wkind, t->handle, (int32_t)res);
    wait_unlink(t); t->wkind = 0; t->wres = res;
    // woke 最后写：block_inner 可能不持 G 轮询它
    // woke last: block_inner may poll it without G
    __atomic_store_n(&t->woke, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_wakes, g_wakes + 1, __ATOMIC_RELAXED);
    if (t->spinning) __atomic_store_n(&g_wake_skips, g_wake_skips + 1, __ATOMIC_RELAXED);
    else pthread_cond_signal(&t->cv);
    note_runnable(t);
}
// 挂起直到被唤醒或超时（ns<0 无限、0 立即超时）；返回 wres 或 R_TIMEOUT
// Suspend until woken or timed out (ns<0 infinite, 0 immediate timeout); returns wres or R_TIMEOUT
static int64_t block_inner(thr_t *t, int kind, int64_t ns);
// [ETERNAL] Emulated core migration. GetCurrentProcessorNumber returned the static ideal core, so every thread with a multi-core
// mask reported the same core forever. Eternal's job manager queues jobs per core (the queue of the core the submitter runs on):
// the load-screen thread and the render thread (both mask 0x7, both "core 1") put their jobs on the one worker pinned to core 1;
// that worker took the load-screen job, which waits for the render thread to finish its Run, while the render thread waited for
// its own job queued behind it on the same worker: the "TELEPORTING" hang after idLoadScreen::LevelLoadCompleted() (0/4 boots
// 30.10). On Horizon two threads running at the same time are on different cores. Here a thread with several cores in its mask
// takes, whenever it becomes running, the allowed core with the fewest running guest threads (its last core on a tie), and
// GetCurrentProcessorNumber reports it; a single-core mask always gets its core. Under G. DM_VCORE=0: the old static answer.
static int g_vrun[64]; static _Atomic int g_vcore_on = -1;
#ifdef DM_GAME_ETERNAL
static int csched_on(void);
// [6.1 3.12] Without the core scheduler (DM_CORE_SCHED=0, the default) the running counts of the emulated cores 0-3 live in one word,
// 16 bits a core: vcore_enter picks the least-held allowed core and counts itself there in one CAS, so a DM_NATIVE_OS_FAST nn::os
// sleep (dm_nos_wait_begin / _end) leaves and takes its core without G and two threads that enter at once still see each other (the
// TELEPORTING fix needs two running threads on different cores). The Switch has cores 0-3: mask bits above 3 are ignored. With the
// core scheduler on, its bookkeeping (g_vrun, under G) is used, as before
static _Atomic uint64_t g_vrun_w;
static inline int vrun_of(uint64_t w, int c) { return (int)(w >> (16 * c) & 0xffff); }
int dm_thread_vrun(int c) { return c >= 0 && c < 4 ? vrun_of(atomic_load(&g_vrun_w), c) : 0; }   // (the census and the tests)
#endif
static void vcore_leave(thr_t *t) {
#ifdef DM_GAME_ETERNAL
    if (!csched_on()) { const int c = atomic_exchange(&t->vcore, -1); if (c >= 0) { t->vlast = c; atomic_fetch_sub(&g_vrun_w, 1ull << (16 * c)); } return; }
#endif
    if (t->vcore >= 0) { g_vrun[t->vcore]--; t->vlast = t->vcore; t->vcore = -1; }
}
static void vcore_enter(thr_t *t) {
    if (atomic_load_explicit(&g_vcore_on, memory_order_relaxed) < 0) { const char *e = getenv("DM_VCORE"); atomic_store(&g_vcore_on, !(e && *e == '0')); }
    if (!g_vcore_on || t->vcore >= 0) return;
#ifdef DM_GAME_ETERNAL
    if (!csched_on()) {
        const uint64_t tm = __atomic_load_n(&t->mask, __ATOMIC_RELAXED); const int tc = t->core;   // (SetThreadCoreMask writes them under G)
        uint64_t m = (tm ? tm : (tc >= 0 && tc < 64 ? 1ull << tc : 1)) & 0xf; if (!m) m = 1;
        const int last = t->vlast; uint64_t w = atomic_load(&g_vrun_w); int best;
        do {
            best = -1;
            for (int c = 0; c < 4; c++) if (m >> c & 1) { const int n = vrun_of(w, c), nb = best < 0 ? 0 : vrun_of(w, best); if (best < 0 || n < nb || (n == nb && c == last)) best = c; }
        } while (!atomic_compare_exchange_weak(&g_vrun_w, &w, w + (1ull << (16 * best))));
        int was = -1;
        if (!atomic_compare_exchange_strong(&t->vcore, &was, best)) atomic_fetch_sub(&g_vrun_w, 1ull << (16 * best));   // entered meanwhile (under G by another thread)
        return;
    }
#endif
    uint64_t m = t->mask ? t->mask : (t->core >= 0 ? 1ull << t->core : 1); int best = -1;
    for (int c = 0; c < 64; c++) if (m >> c & 1) { if (best < 0 || g_vrun[c] < g_vrun[best] || (g_vrun[c] == g_vrun[best] && c == t->vlast)) best = c; }
    if (best < 0) best = 0;
    t->vcore = best; g_vrun[best]++;
}
// [ETERNAL] Horizon core scheduling, DM_CORE_SCHED: 0 = off (default: every guest thread runs at once on the host CPUs),
// 1 = core tokens switched at thread SVCs only, 2 = preemptive (below, DM_CS2).
// Mode 1 (default off since 30.10 15:20: without preemption inside guest code a thread that holds a core and makes no thread SVC
// starves the others (main thread: 24k waits of 20 ms in a level), and it did not avoid the TELEPORTING cycle). A Switch core runs
// one thread at a time, the highest-priority runnable one whose mask allows it; a thread pinned to one core does not run while a
// higher-priority thread occupies that core. On the phone every guest thread ran at once on 8 CPUs, so a worker pinned to core 1
// (prio 45) took the load-screen job next to the prio-43 render / load-screen threads and the three waited on each other (the
// TELEPORTING hang). Here a guest thread holds a core token while it runs guest code: becoming runnable (start, wake from a wait,
// end of a yield) it takes a free allowed core, else asks the lowest-priority holder of an allowed core with a worse priority to
// give it up at its next thread SVC (it cannot be stopped inside guest code), and waits; a released core goes to the best waiter
// (priority, then arrival). A thread that waited DM_CORE_SCHED_MAX_US (default 20000) runs anyway on its least-held core
// (liveness: a spinning holder never reaches an SVC; counted, logged). Host-owned guest threads hold no token.
static int g_csched = -1; static uint64_t g_csched_max_ns, g_csched_over, g_csched_waits, g_csched_preempts;
#ifdef DM_CS2
// ---------- [ETERNAL] DM_CORE_SCHED=2: preemptive Horizon cores ----------
// Horizon semantics emulated (mesosphere KScheduler): each of the cores 0-3 runs one guest thread at a time; a runnable thread runs
// only on a core its affinity mask allows; the core goes to the best (numerically lowest) priority, equal priorities in arrival
// order (a yield / a time slice puts the thread behind its equals); a higher-priority thread that becomes runnable preempts the
// worst-priority thread on one of its cores at once (at any instruction), or moves a thread whose mask allows an idle core there
// (KScheduler's migration to idle cores); blocked / sleeping threads hold no core. Not emulated: exact Horizon time-slice lengths
// (DM_CORE_SCHED_SLICE_US, default 2000, stands in for the preemption a spinning equal-priority thread gets from the rest of the
// system), priority inheritance, dynamic priority changes of a running thread.
// Mechanics. Bookkeeping (t->vcore, g_vrun[], waiters with core_wait) lives under G. A thread asking for a core takes a free allowed
// one, else marks a victim (t->preempt) and sends it DM_CS2_SIG with tgkill, then waits on its condition variable (core_request).
// The victim's signal handler gives the core up only when the interrupted pc is in a guest module and it is not inside an SVC
// (hdepth == 0): then it holds no host lock (G is never held across guest code), so blocking there is safe. Otherwise (host code:
// an HLE import, the dirty-page fault hook, libc, the driver) it returns at once, leaving t->preempt set: the thread gives the core
// up when it leaves its next SVC (dm_csched_svc_leave) or when a later signal (the scheduler resends each slice, backing off while
// it keeps landing in host code) finds it back in guest code.
// Async-signal safety: the handler reads only the thread's TSD pointer, atomics, the module table (fixed after load) and the
// ucontext pc, and calls only clock_gettime and the futex syscall; it never takes G or allocates. It parks with a CAS on t->pk
// (NONE -> PARKED), wakes the scheduler thread (futex on g_cs_kick) and futex-waits on t->pk. The scheduler thread does the
// bookkeeping under G (PARKED -> QUEUED: core released and granted to the best waiter, the thread queued as a waiter) and a grant
// sets QUEUED -> GRANTED and futex-wakes it. Liveness: past DM_CORE_SCHED_MAX_US (default 50000) the handler CASes its state to
// TIMEOUT and returns (runs without a grant; the next settle under G gives it its least-held core, counted as a safety-net run);
// core_request's condition wait has the same limit. errno is saved and restored; SA_RESTART restarts interrupted host syscalls;
// SA_ONSTACK runs the handler on the per-thread crash alternate stack (guest stacks can be small); SIGSEGV / SIGBUS (crash.c, the
// dirty tracker's fault hook) are not touched: a preemption signal landing inside them sees a host pc and returns.
// Threads blocked inside host code (a GPU wait in an NVN call, a host mutex) are not in an SVC wait and would keep their core: the
// scheduler thread reads /proc/self/task/<tid>/stat of the owners a waiter has waited a slice for, outside G, and takes the core of
// one sleeping in the kernel (S / D) away (a steal: t->nocore), as it does with a preempted owner whose last two signals found it
// running host code (driver / HLE work that has no Switch equivalent); such a thread gets a core again at its next SVC exit or
// when a resent signal finds it back in guest code. Resends go only to threads not sleeping in the kernel (no needless EINTR).
// The DOOM same-core handoff is off in this mode (the woken thread preempts the holder of its core itself); SleepThread gives
// the core up while sleeping, a yield gives it to a waiting equal / better thread there (-2: any), a spin-wait back-off to any.
// Off by default; DM_CORE_SCHED=2 turns it on, DM_CORE_SCHED_SLICE_US / DM_CORE_SCHED_MAX_US tune it; [sched] line every ~10 s.
#define DM_CS2_SIG (SIGRTMIN + 3)   // SIGRTMIN + 4 is the dump's thread_suspend (android/compat/mach_thread.c)
enum { PK_NONE, PK_PARKED, PK_QUEUED, PK_GRANTED, PK_TIMEOUT };
static uint64_t g_cs_slice_ns;
static _Atomic int g_cs_kick;
static struct {
    _Atomic uint64_t sig_got, sig_park, sig_defer, sig_stale, sig_over;   // handler side
    uint64_t grants, grant_free, waits, req_prio, req_slice, req_migr, sent, resent, svc_honor, steals, steals_run, steal_chk, over_cv,
             over_settle, yields_rel, sleeps_rel, spins_rel, wait_ns_max, wait_ns_max_all;   // under G
} g_cs;
static long cs2_futex(_Atomic int *a, int op, int v, const struct timespec *ts) { return syscall(SYS_futex, (int *)a, op, v, ts, NULL, 0); }
static void cs2_kick(void) { atomic_fetch_add(&g_cs_kick, 1); cs2_futex(&g_cs_kick, FUTEX_WAKE_PRIVATE, 1, NULL); }
static uint64_t cs2_mono(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static void cs2_on_signal(int sig, siginfo_t *si, void *uc_) {
    (void)sig; (void)si;
    int e = errno;
    thr_t *t = pthread_getspecific(g_keythr);
    if (!t || t->host_owned || t->exited) goto out;
    atomic_fetch_add(&g_cs.sig_got, 1);
    if (!atomic_load(&t->preempt) && !atomic_load(&t->nocore)) { atomic_fetch_add(&g_cs.sig_stale, 1); goto out; }
    if (atomic_load(&t->hdepth) || !module_of((const void *)(uintptr_t)UC_PC((ucontext_t *)uc_))) {   // host code: defer
        atomic_store(&t->sig_defer, 1); atomic_fetch_add(&g_cs.sig_defer, 1); goto out; }
    { int z = PK_NONE; if (!atomic_compare_exchange_strong(&t->pk, &z, PK_PARKED)) { atomic_fetch_add(&g_cs.sig_stale, 1); goto out; } }
    atomic_fetch_add(&g_cs.sig_park, 1);
    cs2_kick();
    for (uint64_t t0 = cs2_mono();;) {
        int v = atomic_load(&t->pk);
        if (v == PK_GRANTED) { atomic_store(&t->pk, PK_NONE); break; }
        uint64_t w = cs2_mono() - t0;
        if (w >= g_csched_max_ns) {   // liveness: run without a grant, the next settle under G books a core for it
            if (atomic_compare_exchange_strong(&t->pk, &v, PK_TIMEOUT)) { atomic_fetch_add(&g_cs.sig_over, 1); cs2_kick(); break; }
            continue;
        }
        uint64_t rem = g_csched_max_ns - w; struct timespec ts = {(time_t)(rem / 1000000000u), (long)(rem % 1000000000u)};
        cs2_futex(&t->pk, FUTEX_WAIT_PRIVATE, v, &ts);
    }
out:
    errno = e;
}
static void cs2_signal(thr_t *t) {   // holding G
    if (!t->mport || t->exited) return;
    t->sig_ns = now_ns(); g_cs.sent++;
    syscall(SYS_tgkill, (int)getpid(), (int)t->mport, DM_CS2_SIG);
}
static void cs2_thread_init(void) {   // on each guest thread: the preemption signal is never blocked there
    sigset_t s; sigemptyset(&s); sigaddset(&s, DM_CS2_SIG); pthread_sigmask(SIG_UNBLOCK, &s, NULL);
}
static void *cs2_main(void *arg);
static void guest_timer_slack(void);
static void cs2_init(void) {   // holding G (first csched_on)
    const char *e = getenv("DM_CORE_SCHED_SLICE_US"); g_cs_slice_ns = (uint64_t)(e && atoi(e) > 0 ? atoi(e) : 2000) * 1000;
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = cs2_on_signal; sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART; sigemptyset(&sa.sa_mask);
    if (sigaction(DM_CS2_SIG, &sa, NULL)) die("[sched] sigaction %d errno %d", DM_CS2_SIG, errno);
    pthread_t th; if (pthread_create(&th, NULL, cs2_main, NULL)) die("[sched] scheduler thread");
    pthread_detach(th);
}
#endif
static int csched_on(void) {
    if (g_csched < 0) { const char *e = getenv("DM_CORE_SCHED"); int v = e ? atoi(e) : 0; if (v < 0 || v > 2) v = 0;
#ifndef DM_CS2
        if (v == 2) v = 1;   // no preemptive mode on this host
#endif
        e = getenv("DM_CORE_SCHED_MAX_US"); g_csched_max_ns = (uint64_t)(e && atoi(e) > 0 ? atoi(e) : v == 2 ? 50000 : 20000) * 1000;
        g_csched = v;
#ifdef DM_CS2
        if (v == 2) { cs2_init(); LOG("[sched] DM_CORE_SCHED=2 (preemptive Horizon cores 0-3: signal %d, slice %llu us, max wait %llu us)", DM_CS2_SIG, (unsigned long long)(g_cs_slice_ns / 1000), (unsigned long long)(g_csched_max_ns / 1000)); }
        else
#endif
        LOG("[sched] DM_CORE_SCHED=%d (Horizon core tokens, max wait %llu us)", g_csched, (unsigned long long)(g_csched_max_ns / 1000)); }
    return g_csched;
}
static uint64_t core_mask_of(thr_t *t) { uint64_t m = (t->mask ? t->mask : (t->core >= 0 ? 1ull << t->core : 1)) & 0xf; return m ? m : 1; }
#ifdef DM_CS2
static void core_grant(int c);
static int cs2_least_held(thr_t *t) { uint64_t m = core_mask_of(t); int c2 = -1; for (int c = 0; c < 4; c++) if ((m >> c & 1) && (c2 < 0 || g_vrun[c] < g_vrun[c2])) c2 = c; return c2 < 0 ? 0 : c2; }
static int cs2_free_for(thr_t *t) { uint64_t m = core_mask_of(t); int best = -1; for (int c = 0; c < 4; c++) if ((m >> c & 1) && !g_vrun[c] && (best < 0 || c == t->vlast)) best = c; return best; }
static void cs2_take(thr_t *t, int c) { t->vcore = c; g_vrun[c]++; t->own_ns = now_ns(); }
static void cs2_assign(thr_t *b, int c) {   // holding G: waiter b gets core c
    uint64_t w = now_ns() - b->core_want_ns; if (w > g_cs.wait_ns_max) g_cs.wait_ns_max = w; if (w > g_cs.wait_ns_max_all) g_cs.wait_ns_max_all = w;
    b->core_wait = 0; cs2_take(b, c); g_cs.grants++;
    if (b->core_park) {
        b->core_park = 0; int q = PK_QUEUED;
        if (atomic_compare_exchange_strong(&b->pk, &q, PK_GRANTED)) cs2_futex(&b->pk, FUTEX_WAKE_PRIVATE, 1, NULL);
        else atomic_store(&b->pk, PK_NONE);   // its handler gave up waiting (TIMEOUT) and runs: it owns c now
    } else pthread_cond_broadcast(&b->cv);
}
// Holding G: ask an owner of one of w's cores to give it up. equal_ok: an equal priority counts (time slice). Returns 0 none,
// 1 w's own request is still pending, 2 priority, 3 slice, 4 migration (the owner's mask allows an idle core). Owners already
// asked (by anyone) or parking are skipped
static int cs2_preempt_for(thr_t *w, int equal_ok) {
    uint64_t m = core_mask_of(w), freem = 0; thr_t *mig = NULL, *vic = NULL; int pending = 0;
    for (int c = 0; c < 4; c++) if (!g_vrun[c]) freem |= 1ull << c;
    for (thr_t *o = g_all; o; o = o->all) {
        if (o == w || o->vcore < 0 || o->vcore > 3 || !(m >> o->vcore & 1) || o->host_owned || o->exited) continue;
        if (o->preempt || atomic_load(&o->pk) != PK_NONE) { pending |= o->preempt_by == w->handle; continue; }
        if (core_mask_of(o) & freem) { if (!mig || o->prio > mig->prio) mig = o; continue; }
        if ((o->prio > w->prio || (equal_ok && o->prio == w->prio)) && (!vic || o->prio > vic->prio || (o->prio == vic->prio && o->own_ns < vic->own_ns))) vic = o;
    }
    if (pending) return 1;
    thr_t *v = mig ? mig : vic; if (!v) return 0;
    v->preempt = 1; v->preempt_by = w->handle; v->sig_gap = 1; atomic_store(&v->sig_defer, 0); cs2_signal(v);
    if (mig) { g_cs.req_migr++; return 4; }
    if (v->prio == w->prio) { g_cs.req_slice++; return 3; }
    g_cs.req_prio++; return 2;
}
static void cs2_park_queue(thr_t *t) {   // holding G: t's handler parked (pk is QUEUED now): give its core up, queue it
    int c = t->vcore;
    if (c >= 0) vcore_leave(t);
    t->preempt = 0; atomic_store(&t->nocore, 0); t->sig_gap = 1;
    t->core_wait = 1; t->core_park = 1; t->core_want_ns = now_ns(); g_cs.waits++;
    // another idle allowed core first (a migration, or a mask change): granting c first could hand c straight back to t when it
    // is the best waiter there, and the thread that asked for c would ask again at once
    uint64_t m = core_mask_of(t); int f = -1;
    for (int k = 0; k < 4 && f < 0; k++) if (k != c && (m >> k & 1) && !g_vrun[k]) f = k;
    if (f >= 0) { cs2_assign(t, f); g_cs.grant_free++; }
    if (c >= 0 && !g_vrun[c]) core_grant(c);   // the best waiter there (t itself when none is better)
    if (t->core_wait) cs2_preempt_for(t, 0);
}
static void cs2_settle(thr_t *t) {   // holding G: book what t's signal handler did
    int v = atomic_load(&t->pk);
    if (v == PK_PARKED) { if (atomic_compare_exchange_strong(&t->pk, &v, PK_QUEUED)) { cs2_park_queue(t); return; } }
    if (v == PK_TIMEOUT) {
        if (t->core_wait && t->core_park) { t->core_wait = 0; t->core_park = 0; cs2_take(t, cs2_least_held(t)); }
        atomic_store(&t->pk, PK_NONE); g_cs.over_settle++;
    }
}
static int cs2_has_waiter(thr_t *t, int any) {   // holding G: a waiter could take t's core (any: lower priorities too)
    if (t->vcore < 0) return 0;
    for (thr_t *w = g_all; w; w = w->all) if (w->core_wait && (core_mask_of(w) >> t->vcore & 1) && (any || w->prio <= t->prio)) return 1;
    return 0;
}
// [ETERNAL] Horizon keeps a thread on its active core (initially the ideal core): a woken thread goes to that core's queue and
// preempts a worse-priority thread running there; it migrates only when its core is taken by an equal or better thread and another
// allowed core is idle. Taking any free core instead (30.10) put the render thread V (ideal core 1, prio 43) on core 0 / 2 while
// core 1 was free, so the core-1-pinned job worker (prio 45) ran and took the load-screen job V waits for; on the Switch the worker
// cannot run while V is runnable on core 1, and V picks the job up itself (the TELEPORTING cycle). DM_CORE_SCHED_HOME=0: any free core.
static int cs2_home(thr_t *t) {
    uint64_t m = core_mask_of(t);
    if (t->vlast >= 0 && t->vlast < 4 && (m >> t->vlast & 1)) return t->vlast;
    if (t->core >= 0 && t->core < 4 && (m >> t->core & 1)) return t->core;
    return __builtin_ctzll(m);
}
static thr_t *cs2_owner(int c) { for (thr_t *o = g_all; o; o = o->all) if (o->vcore == c && !o->exited) return o; return NULL; }
static void cs2_request(thr_t *t) {   // holding G; returns holding a core (or past the liveness limit)
    cs2_settle(t); atomic_store(&t->nocore, 0);
    if (t->vcore >= 0) return;
    static int home_on = -1; if (home_on < 0) { const char *e = getenv("DM_CORE_SCHED_HOME"); home_on = !(e && *e == '0'); }
    int c = -1, asked = 0;
    if (home_on) {
        const int h = cs2_home(t);
        if (!g_vrun[h]) c = h;
        else { thr_t *o = cs2_owner(h);
            if (o && o != t && o->prio > t->prio && !o->host_owned) {   // a worse thread runs on our core: preempt it, stay
                if (!o->preempt && atomic_load(&o->pk) == PK_NONE) { o->preempt = 1; o->preempt_by = t->handle; o->sig_gap = 1; atomic_store(&o->sig_defer, 0); cs2_signal(o); g_cs.req_prio++; }
                asked = 1;
            } else c = cs2_free_for(t);   // an equal or better thread has it: migrate to an idle allowed core if there is one
        }
    } else c = cs2_free_for(t);
    if (c >= 0) { cs2_take(t, c); g_cs.grants++; g_cs.grant_free++; return; }
    t->core_wait = 1; t->core_park = 0; t->core_want_ns = now_ns(); g_cs.waits++;
    if (!asked) cs2_preempt_for(t, 0);
    cs2_kick();   // the scheduler thread switches to slice cadence
    while (t->core_wait) {
        uint64_t waited = now_ns() - t->core_want_ns;
        if (waited >= g_csched_max_ns) {   // liveness
            t->core_wait = 0; cs2_take(t, cs2_least_held(t));
            uint64_t n = ++g_cs.over_cv; if (!(n & (n - 1))) LOG("[sched] thread %#x (prio %d mask %#llx) ran without a free core after %llu us (%llu times)", t->handle, t->prio, (unsigned long long)core_mask_of(t), (unsigned long long)(waited / 1000), (unsigned long long)n);
            break;
        }
        struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl); uint64_t left = g_csched_max_ns - waited; if (left > 2000000) left = 2000000;
        dl.tv_nsec += (long)left; while (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; }
        G_left(); pthread_cond_timedwait(&t->cv, &G, &dl); G_took(__LINE__);
    }
}
#endif
static void core_grant(int c) {   // holding G: core c just became free
    thr_t *b = NULL;
    for (thr_t *w = g_all; w; w = w->all) if (w->core_wait && (core_mask_of(w) >> c & 1) && (!b || w->prio < b->prio || (w->prio == b->prio && w->core_want_ns < b->core_want_ns))) b = w;
    if (!b) return;
#ifdef DM_CS2
    if (g_csched == 2) { cs2_assign(b, c); return; }
#endif
    b->core_wait = 0; b->vcore = c; g_vrun[c]++; pthread_cond_broadcast(&b->cv);
}
static void core_release(thr_t *t) {   // holding G
#ifdef DM_CS2
    if (g_csched == 2) { cs2_settle(t); atomic_store(&t->nocore, 0); t->preempt = 0; }
#endif
    if (t->vcore < 0) return;
    int c = t->vcore; vcore_leave(t); t->preempt = 0;
    if (!g_vrun[c]) core_grant(c);
}
static void core_request(thr_t *t) {   // holding G; returns holding a core (or past the liveness limit)
    if (!csched_on() || t->host_owned) { vcore_enter(t); return; }
#ifdef DM_CS2
    if (g_csched == 2) { cs2_request(t); return; }
#endif
    if (t->vcore >= 0) return;
    uint64_t m = core_mask_of(t); int best = -1;
    for (int c = 0; c < 4; c++) if ((m >> c & 1) && !g_vrun[c] && (best < 0 || c == t->vlast)) best = c;
    if (best >= 0) { t->vcore = best; g_vrun[best]++; return; }
    thr_t *victim = NULL;   // a worse-priority holder of an allowed core gives it up at its next thread SVC
    for (thr_t *o = g_all; o; o = o->all) if (o->vcore >= 0 && (m >> o->vcore & 1) && o->prio > t->prio && (!victim || o->prio > victim->prio)) victim = o;
    if (victim && !victim->preempt) { victim->preempt = 1; g_csched_preempts++; }
    t->core_wait = 1; t->core_want_ns = now_ns(); g_csched_waits++;
    while (t->core_wait) {
        uint64_t waited = now_ns() - t->core_want_ns;
        if (waited >= g_csched_max_ns) {   // liveness: run anyway on the allowed core with the fewest holders
            t->core_wait = 0; int c2 = -1; for (int c = 0; c < 4; c++) if ((m >> c & 1) && (c2 < 0 || g_vrun[c] < g_vrun[c2])) c2 = c;
            t->vcore = c2; g_vrun[c2]++;
            uint64_t nover = ++g_csched_over; if (!(nover & (nover - 1))) LOG("[sched] thread %#x (prio %d mask %#llx) ran without a free core after %llu us (%llu times; waits %llu, preempt requests %llu)", t->handle, t->prio, (unsigned long long)m, (unsigned long long)(waited / 1000), (unsigned long long)g_csched_over, (unsigned long long)g_csched_waits, (unsigned long long)g_csched_preempts);
            break;
        }
        struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl); uint64_t left = g_csched_max_ns - waited; if (left > 2000000) left = 2000000;
        dl.tv_nsec += (long)left; while (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; }
        G_left(); pthread_cond_timedwait(&t->cv, &G, &dl); G_took(__LINE__);
    }
}
#ifdef DM_CS2
// The scheduler host thread: books parked signal handlers (woken by g_cs_kick), and once per slice preempts for waiters that have
// waited a slice (equal priorities rotate), resends preemption signals that landed in host code (backing off 1, 2, 4 .. 16 slices),
// drops requests no waiter needs any more,
// takes the cores of owners sleeping in host code that a waiter has waited a slice for (read outside G), and logs every ~10 s
static char cs2_tstate(int tid) {   // the state letter of /proc/self/task/<tid>/stat (0 = unreadable)
    char path[64], buf[256]; snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
    int fd = open(path, O_RDONLY | O_CLOEXEC); if (fd < 0) return 0;
    ssize_t n = read(fd, buf, sizeof buf - 1); close(fd); if (n <= 0) return 0; buf[n] = 0;
    char *p = strrchr(buf, ')'); return p && p[1] == ' ' ? p[2] : 0;
}
// Candidates for a /proc state read outside G: CK_STEAL = an owner a waiter has waited a slice for, CK_SIG = a resend. A resend
// goes only to a thread that is not sleeping in the kernel: a signal there would only interrupt its host syscall (poll / select
// return EINTR to the guest even under SA_RESTART); a sleeping owner of a wanted core is stolen instead
enum { CK_STEAL, CK_SIG };
#define CS2_NCAND 16
typedef struct { thr_t *t; uint32_t h; int tid, kind; } cs2_cand_t;
static void cs2_cand_add(cs2_cand_t *cand, int *nc, thr_t *o, int kind) {
    if (*nc >= CS2_NCAND) return;
    for (int i = 0; i < *nc; i++) if (cand[i].t == o && cand[i].kind == kind) return;
    cand[(*nc)++] = (cs2_cand_t){o, o->handle, (int)o->mport, kind};
}
static int cs2_tick(uint64_t now, int slice_due, cs2_cand_t *cand, int *nc) {   // holding G; returns 1 while anything is pending
    int busy = 0;
    for (thr_t *t = g_all; t; t = t->all) if (!t->exited && !t->host_owned) cs2_settle(t);
    for (thr_t *t = g_all; t; t = t->all) {
        if (t->exited || t->host_owned) continue;
        if (t->core_wait) {
            busy = 1;
            if (slice_due && now - t->core_want_ns >= g_cs_slice_ns) {
                cs2_preempt_for(t, 1);
                uint64_t m = core_mask_of(t);   // owners that may sit blocked in host code: checked outside G
                for (thr_t *o = g_all; o && *nc < CS2_NCAND; o = o->all) {
                    if (o->vcore < 0 || o->vcore > 3 || !(m >> o->vcore & 1) || o->host_owned || o->exited || !o->mport) continue;
                    if (now - o->own_ns < g_cs_slice_ns || now - o->steal_ns < 4 * g_cs_slice_ns) continue;
                    o->steal_ns = now; cs2_cand_add(cand, nc, o, CK_STEAL);
                }
            }
        }
        if (t->preempt && t->vcore >= 0 && (core_mask_of(t) >> t->vcore & 1) && !cs2_has_waiter(t, 1)) t->preempt = 0;   // nobody wants its core any more
        if ((t->preempt && t->vcore >= 0) || atomic_load(&t->nocore)) {
            busy = 1;
            if (slice_due && t->mport && !atomic_load(&t->hdepth) && atomic_load(&t->pk) == PK_NONE && now - t->sig_ns >= g_cs_slice_ns * (uint64_t)(t->sig_gap > 0 ? t->sig_gap : 1)) {
                if (atomic_exchange(&t->sig_defer, 0)) { if (t->sig_gap < 16) t->sig_gap = t->sig_gap > 0 ? t->sig_gap * 2 : 2; }
                else t->sig_gap = 1;
                t->sig_ns = now; cs2_cand_add(cand, nc, t, CK_SIG);
            }
        }
    }
    return busy;
}
static int cs2_live(thr_t *o, uint32_t h) { for (thr_t *u = g_all; u; u = u->all) if (u == o) return o->handle == h && !o->exited; return 0; }
static void cs2_steal(thr_t *o) {   // holding G: o was seen sleeping in the kernel while a waiter wants its core
    if (o->vcore < 0 || o->vcore > 3 || atomic_load(&o->pk) != PK_NONE || now_ns() - o->own_ns < g_cs_slice_ns) return;   // a fresh grant may not have woken yet
    int c = o->vcore, want = 0;
    for (thr_t *w = g_all; w && !want; w = w->all) want = w->core_wait && (core_mask_of(w) >> c & 1);
    if (!want) return;
    vcore_leave(o); o->preempt = 0; atomic_store(&o->nocore, 1); o->sig_ns = now_ns(); o->sig_gap = 1; atomic_store(&o->sig_defer, 0); g_cs.steals++;
    if (!g_vrun[c]) core_grant(c);
}
static void cs2_cand_do(cs2_cand_t *c, char st) {   // holding G
    if (!cs2_live(c->t, c->h)) return;
    thr_t *t = c->t; int sleeping = st == 'S' || st == 'D';
    if (c->kind == CK_STEAL) { if (sleeping) cs2_steal(t); return; }
    if (sleeping) { atomic_store(&t->sig_defer, 1); if (t->preempt) cs2_steal(t); return; }   // still in host code: next resend later
    // asked to give its core up and the last two signals found it running host code (driver / HLE work, no Switch equivalent):
    // its core is taken too, rather than the waiter waiting for the safety net
    if (t->preempt && t->vcore >= 0 && t->sig_gap >= 4) { uint64_t n = g_cs.steals; cs2_steal(t); g_cs.steals_run += g_cs.steals - n; return; }
    if (atomic_load(&t->hdepth) || atomic_load(&t->pk) != PK_NONE || !((t->preempt && t->vcore >= 0) || atomic_load(&t->nocore))) return;
    cs2_signal(t); g_cs.resent++;
}
static void cs2_owners(char *own, size_t n, int *nw) {   // holding G: the per-core owners and the number of core waiters
    int q = 0; *nw = 0; own[0] = 0;
    for (int c = 0; c < 4; c++) { thr_t *o = NULL; for (thr_t *t = g_all; t && !o; t = t->all) if (!t->exited && t->vcore == c) o = t;
        q += snprintf(own + q, n - q, " c%d=%s%x", c, o ? "0x" : "-", o ? o->handle : 0); }
    for (thr_t *t = g_all; t; t = t->all) *nw += !t->exited && t->core_wait;
}
static void cs2_log(double secs, const char *own, int nw) {   // after G: the counters are read racily
    LOG("[sched] %.1fs: grants %llu (free %llu) waits %llu max wait %.2f ms (all-time %.2f) | preempt requests prio %llu slice %llu migrate %llu"
        " | signals sent %llu (resent %llu) got %llu: parked in guest %llu, deferred in host %llu, stale %llu | honored at SVC exit %llu"
        " | steals %llu (running host code %llu; /proc state checks %llu) | safety net %llu (cv %llu, signal %llu) | released yields %llu sleeps %llu spins %llu | owners%s waiting %d",
        secs, (unsigned long long)g_cs.grants, (unsigned long long)g_cs.grant_free, (unsigned long long)g_cs.waits, g_cs.wait_ns_max / 1e6, g_cs.wait_ns_max_all / 1e6,
        (unsigned long long)g_cs.req_prio, (unsigned long long)g_cs.req_slice, (unsigned long long)g_cs.req_migr,
        (unsigned long long)g_cs.sent, (unsigned long long)g_cs.resent, (unsigned long long)atomic_load(&g_cs.sig_got), (unsigned long long)atomic_load(&g_cs.sig_park),
        (unsigned long long)atomic_load(&g_cs.sig_defer), (unsigned long long)atomic_load(&g_cs.sig_stale), (unsigned long long)g_cs.svc_honor,
        (unsigned long long)g_cs.steals, (unsigned long long)g_cs.steals_run, (unsigned long long)g_cs.steal_chk, (unsigned long long)(g_cs.over_cv + atomic_load(&g_cs.sig_over)),
        (unsigned long long)g_cs.over_cv, (unsigned long long)atomic_load(&g_cs.sig_over),
        (unsigned long long)g_cs.yields_rel, (unsigned long long)g_cs.sleeps_rel, (unsigned long long)g_cs.spins_rel, own, nw);
    g_cs.wait_ns_max = 0;
}
static void *cs2_main(void *arg) {
    (void)arg;
#if defined(__linux__)
    prctl(PR_SET_NAME, (unsigned long)"dm-csched", 0, 0, 0);
#endif
    guest_timer_slack();
    int seen = atomic_load(&g_cs_kick), busy = 1;
    uint64_t last_slice = 0, last_log = now_ns();
    for (;;) {
        uint64_t to = busy ? g_cs_slice_ns : 50000000ull;
        struct timespec ts = {(time_t)(to / 1000000000u), (long)(to % 1000000000u)};
        cs2_futex(&g_cs_kick, FUTEX_WAIT_PRIVATE, seen, &ts);
        seen = atomic_load(&g_cs_kick);
        cs2_cand_t cand[CS2_NCAND]; int nc = 0, nw = 0, logit; char own[96];
        G_LOCK();   // now is read under G: every time stamp compared with it (core_want_ns, own_ns, sig_ns) was written under G
        uint64_t now = now_ns(); int slice_due = now - last_slice >= g_cs_slice_ns * 9 / 10; if (slice_due) last_slice = now;
        busy = cs2_tick(now, slice_due, cand, &nc);
        if ((logit = now - last_log >= 10000000000ull)) cs2_owners(own, sizeof own, &nw);
        G_UNLOCK();
        if (nc) {
            char st[CS2_NCAND]; for (int i = 0; i < nc; i++) st[i] = cs2_tstate(cand[i].tid);
            G_LOCK(); g_cs.steal_chk += (uint64_t)nc; for (int i = 0; i < nc; i++) cs2_cand_do(&cand[i], st[i]); G_UNLOCK();
        }
        if (logit) { cs2_log((now - last_log) / 1e9, own, nw); last_log = now; }
    }
    return NULL;
}
#endif
// [ETERNAL] Every SVC (hle.c gate_dispatch): an SVC is host code for the preemption signal (hdepth); leaving it is where a
// preemption that found the thread in host code is honored, and where a thread whose core was taken while it slept in host code
// gets one again. NULL / no-op unless DM_CORE_SCHED=2
#ifdef DM_GAME_ETERNAL
void *dm_csched_svc_enter(void) {
#ifdef DM_CS2
    if (g_csched != 2) return NULL;
    thr_t *t = pthread_getspecific(g_keythr);
    if (!t || t->host_owned) return NULL;
    atomic_fetch_add(&t->hdepth, 1);
    return t;
#else
    return NULL;
#endif
}
void dm_csched_svc_leave(void *p) {
#ifdef DM_CS2
    thr_t *t = p;
    if (atomic_fetch_sub(&t->hdepth, 1) != 1 || t->exited) return;
    if (!t->preempt && !atomic_load(&t->nocore) && atomic_load(&t->pk) == PK_NONE && t->vcore >= 0) return;
    G_LOCK();
    if (t->preempt && t->vcore >= 0) { g_cs.svc_honor++; core_release(t); }
    core_request(t);
    G_UNLOCK();
#else
    (void)p;
#endif
}
#endif
#ifdef DM_GAME_ETERNAL
// [Р7 2.12] the frame timeline's guest waits (DM_VK_NATIVE_TIMELINE=1: hle_etr_vkn_tline.c; weak - other links have none): every
// blocking wait of a guest thread (kernel waits here, nn::os futex waits of hle_nativeos.c, sleeps / yields) with its time and its
// caller, so "[vkn] timeline/10s" can say what the frame thread waited for between its last QueueFlush and the next frame (Р7: the
// frame was 3.4-6.3 ms longer than both the CPU chain and the GPU). Off: one load of a weak int.
extern int etr_tl_on __attribute__((weak));
void etr_tl_guest_wait(int kind, int sub, uint64_t site, uint64_t t0, uint64_t t1) __attribute__((weak));
enum { TLW_OS = 5, TLW_KERN = 6, TLW_SLEEP = 7 };   // = ETR_TL_W_OS / _KERN / _SLEEP (hle_etr_vkn_tline.h)
static inline int tlw_on(void) { return &etr_tl_on && etr_tl_on && etr_tl_guest_wait; }
static uint64_t tlw_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static uint64_t tlw_site(uint64_t lr) {   // module index + 1 in the top byte, the offset in it (0 = unknown)
    module_t *m = lr ? module_of((const void *)(uintptr_t)lr) : NULL;
    return m ? (uint64_t)(m - g_mod + 1) << 56 | ((lr - (uint64_t)(uintptr_t)m->base) & 0x00ffffffffffffffull) : 0;
}
const char *dm_thread_site_mod(uint64_t site) { const unsigned i = (unsigned)(site >> 56); return i && (int)i <= g_nmod ? g_mod[i - 1].name : "?"; }
// [Р7] every guest thread's CPU and run-queue time (the kernel's schedstat: ns on a CPU, ns runnable but waiting for one), its host
// name and handle; n written. Read once a census (the list under G, the files after)
int dm_thread_cpu_snap(uint32_t *handle, char (*name)[16], uint64_t *run_ns, uint64_t *rq_ns, int cap) {
    if (cap <= 0) return 0;
    int n = 0; int tid[128];
    if (cap > 128) cap = 128;
    G_LOCK();
    for (thr_t *t = g_all; t && n < cap; t = t->all) {
        if (t->exited || !t->mport || t->host_owned) continue;
        handle[n] = t->handle; memcpy(name[n], t->comm, 16); name[n][15] = 0; tid[n] = (int)t->mport; n++;
    }
    G_UNLOCK();
    for (int i = 0; i < n; i++) {
        run_ns[i] = rq_ns[i] = 0;
#if defined(__linux__)
        char path[64]; snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", tid[i]);
        FILE *f = fopen(path, "r");
        if (f) { unsigned long long a = 0, b = 0; if (fscanf(f, "%llu %llu", &a, &b) == 2) { run_ns[i] = a; rq_ns[i] = b; } fclose(f); }
#endif
    }
    return n;
}
#endif
static int64_t block(thr_t *t, int kind, int64_t ns) {
#ifdef DM_GAME_ETERNAL
    const uint64_t tw0 = tlw_on() ? tlw_now() : 0, tw_lr = tw0 ? t->last_lr : 0;   // [Р7] (under G: the wait's own time below)
    int64_t vr;
    if (csched_on()) { core_release(t); vr = block_inner(t, kind, ns); core_request(t); }
    else { vcore_leave(t); vr = block_inner(t, kind, ns); vcore_enter(t); }
    if (tw0 && ns) etr_tl_guest_wait(TLW_KERN, kind, tlw_site(tw_lr), tw0, tlw_now());
    return vr;
#endif   // 启动时间线：按等待种类累计（全线程）+ 主线程单列 | Boot timeline: accumulated by wait kind (all threads) + the main thread listed separately
    if (!g_flag.bootprof) return block_inner(t, kind, ns);
    uint64_t t0 = now_ns(); int64_t r = block_inner(t, kind, ns); uint64_t d = now_ns() - t0;
    static const int id[] = {0, PROF_WAIT_LOCK, PROF_WAIT_CV, PROF_WAIT_ADDR, PROF_WAIT_SYNC};
    dm_prof_add(id[kind & 7], d, 0);
    if (t->handle == 0x1001) dm_prof_add(PROF_MAIN_WAIT, d, 0);
    return r;
}
// [ETERNAL] DM_NATIVE_OS (hle_nativeos.c): a guest thread about to sleep on a host futex standing for an nn::os wait. Like block():
// the emulated core is given up (DM_CORE_SCHED token, else the DM_VCORE running count) and taken again after; the thread is in a
// native wait (a same-core handoff does not wait for it) and the hang dump shows what it waits on. Returns a token for _end (NULL
// for a host thread). Not on the fast paths: only around an actual futex sleep
// [6.1 3.12] DM_NATIVE_OS_FAST=1 (default; hle_nativeos.c reads the same switch) and no core scheduler: the bookkeeping without G. The
// fields are the thread's own (atomics for the readers under G: the handoff's thr_runnable, the dumps), the core count is the CAS
// word of vcore_enter; only a pending handoff (nhand, set by a kernel-path wake) still takes G to clear it. On Horizon an nn::os sleep
// is the thread's own business too: no process-wide lock on the way to sleep or back
static _Atomic int g_nos_fast = -1;
static _Atomic uint64_t g_nos_sleeps_fast, g_nos_sleeps_g;   // sleeps without / with G (the census)
void dm_thread_nos_sleeps(uint64_t *fast, uint64_t *under_g) { *fast = atomic_load(&g_nos_sleeps_fast); *under_g = atomic_load(&g_nos_sleeps_g); }   // (tests)
static int nos_fast(void) {
    int v = atomic_load_explicit(&g_nos_fast, memory_order_relaxed);
    if (v < 0) { const char *e = getenv("DM_NATIVE_OS_FAST"); v = !(e && *e == '0'); atomic_store(&g_nos_fast, v); }
#ifdef DM_GAME_ETERNAL
    return v && !csched_on();
#else
    return 0;
#endif
}
// [6.1 3.12] DM_SVC_CENSUS: G a frame over the window (hle_svc_census.c, with the frames of [vkn] frame/10s; frames <= 0: only restart)
void dm_thread_g_census(double frames) {
    static uint64_t p_fast, p_g;
    const uint64_t sf = atomic_load(&g_nos_sleeps_fast), sg = atomic_load(&g_nos_sleeps_g);
    if (!gstat_on()) return;
    uint64_t n = 0, cont = 0, wait = 0, hold = 0, wmax; int top[8], nt = 0;
    static struct { uint64_t n, cont, wait_ns, hold_ns; } c[GL_N];   // (static: one census thread; the copy is made under G, printed after)
    pthread_mutex_lock(&G);   // (not G_LOCK: the census's own take would count in the window)
    memcpy(c, g_gl, sizeof c); memset(g_gl, 0, sizeof g_gl); wmax = g_gl_wait_max; g_gl_wait_max = 0;
    pthread_mutex_unlock(&G);
    if (frames <= 0) { p_fast = sf; p_g = sg; return; }
    for (int i = 0; i < GL_N; i++) {
        if (!c[i].n && !c[i].cont) continue;
        n += c[i].n; cont += c[i].cont; wait += c[i].wait_ns; hold += c[i].hold_ns;
        int at;
        if (nt < 8) at = nt++; else if (c[i].n > c[top[7]].n) at = 7; else continue;
        top[at] = i;
        for (int j = at; j > 0 && c[top[j]].n > c[top[j - 1]].n; j--) { const int x = top[j]; top[j] = top[j - 1]; top[j - 1] = x; }
    }
    char b[1200]; int o = 0;
    for (int j = 0; j < nt && o < (int)sizeof b - 120; j++) { const int i = top[j];
        o += snprintf(b + o, sizeof b - (size_t)o, "%s:%d %.2f (after a wait %.2f, %.3f ms; held %.3f ms)", j ? "; hle_thread.c" : "hle_thread.c", i, c[i].n / frames, c[i].cont / frames,
                      c[i].wait_ns / frames / 1e6, c[i].hold_ns / frames / 1e6); }
#ifdef DM_GAME_ETERNAL
    const uint64_t w = atomic_load(&g_vrun_w);
    LOG("[os] G/10s [6.1] (the HLE scheduler lock, a frame): taken %.1f, after a wait %.2f (waited %.3f ms, longest %.3f ms in the window), held %.3f ms; "
        "nn::os futex sleeps: bookkeeping without G %.2f, under G %.2f (DM_NATIVE_OS_FAST=%d, DM_CORE_SCHED=%d); emulated cores 0-3 running now %d %d %d %d; by line: %s",
        n / frames, cont / frames, wait / frames / 1e6, wmax / 1e6, hold / frames / 1e6, (sf - p_fast) / frames, (sg - p_g) / frames, atomic_load(&g_nos_fast) > 0, g_csched,
        vrun_of(w, 0), vrun_of(w, 1), vrun_of(w, 2), vrun_of(w, 3), nt ? b : "none");
#else
    LOG("[os] G/10s [6.1] (the HLE scheduler lock, a frame): taken %.1f, after a wait %.2f (waited %.3f ms, longest %.3f ms), held %.3f ms; nn::os sleeps without G %.2f, "
        "under G %.2f; by line: %s", n / frames, cont / frames, wait / frames / 1e6, wmax / 1e6, hold / frames / 1e6, (sf - p_fast) / frames, (sg - p_g) / frames, nt ? b : "none");
#endif
    p_fast = sf; p_g = sg;
}
void *dm_nos_wait_begin(int kind, uint64_t obj, uint64_t lr) {
    thr_t *t = pthread_getspecific(g_keythr);
    if (!t) return NULL;
    if (nos_fast()) {
        atomic_fetch_add_explicit(&g_nos_sleeps_fast, 1, memory_order_relaxed);
        t->native_wait++;
        if (__atomic_load_n(&t->nhand, __ATOMIC_RELAXED)) { G_LOCK(); hand_leave(t); G_UNLOCK(); }
        t->nw_obj = obj; t->nw_lr = lr; t->nw_ns = now_ns(); t->nw_kind = kind;
#ifdef DM_GAME_ETERNAL
        t->tlw_t0 = tlw_on() ? tlw_now() : 0;   // [Р7]
        vcore_leave(t);
#endif
        return t;
    }
    atomic_fetch_add_explicit(&g_nos_sleeps_g, 1, memory_order_relaxed);
    G_LOCK();
    t->native_wait++; hand_leave(t);
    t->nw_kind = kind; t->nw_obj = obj; t->nw_lr = lr; t->nw_ns = now_ns();
#ifdef DM_GAME_ETERNAL
    t->tlw_t0 = tlw_on() ? tlw_now() : 0;   // [Р7]
    if (csched_on()) core_release(t); else vcore_leave(t);
#endif
    G_UNLOCK();
    return t;
}
void dm_nos_wait_end(void *tok) {
    thr_t *t = tok;
    if (!t) return;
    if (nos_fast()) {
        if (!t->native_wait) die("unbalanced native nn::os wait");
        const int nk = t->nw_kind; const uint64_t nlr = t->nw_lr;
        t->nw_kind = 0;
#ifdef DM_GAME_ETERNAL
        vcore_enter(t);
        const uint64_t tw0 = t->tlw_t0; t->tlw_t0 = 0;
#endif
        t->native_wait--;
#ifdef DM_GAME_ETERNAL
        if (tw0 && tlw_on()) etr_tl_guest_wait(TLW_OS, nk, tlw_site(nlr), tw0, tlw_now());   // [Р7]
#else
        (void)nk; (void)nlr;
#endif
        return;
    }
    G_LOCK();
    if (!t->native_wait) die("unbalanced native nn::os wait");
    const int nk = t->nw_kind; const uint64_t nlr = t->nw_lr;
    t->native_wait--; t->nw_kind = 0;
#ifdef DM_GAME_ETERNAL
    if (csched_on()) core_request(t); else vcore_enter(t);
    const uint64_t tw0 = t->tlw_t0; t->tlw_t0 = 0;
#endif
    G_UNLOCK();
#ifdef DM_GAME_ETERNAL
    if (tw0 && tlw_on()) etr_tl_guest_wait(TLW_OS, nk, tlw_site(nlr), tw0, tlw_now());   // [Р7] (after G: the timeline takes no lock of ours)
#else
    (void)nk; (void)nlr;
#endif
}

#ifdef DM_GAME_ETERNAL
// Host-only hang evidence. Never wait for G, dereference a guest object, or do
// file I/O while holding G. Only copy immutable or G-protected fields; the
// last_svc/last_lr counters are deliberately excluded (written outside G).
void dm_thread_wait_snapshot(FILE *f) {
    enum { SNAP_MAX = 128 };
    typedef struct {
        uint32_t handle, wtag;
        uint64_t id, entry, arg, tp, waddr, wkey, nw_obj, nw_lr, nw_ns;
        int started, exited, wkind, woke, native_wait, nw_kind;
    } wait_row;
    wait_row *rows = calloc(SNAP_MAX, sizeof *rows);
    if (!rows) { fprintf(f, "thread_wait_snapshot unavailable: allocation failed\n"); return; }
    int rc = pthread_mutex_trylock(&G);
    if (rc) {
        free(rows);
        fprintf(f, "thread_wait_snapshot unavailable: G trylock=%d holder_tid=%d holder_line=%d\n",
                rc, atomic_load(&g_G_tid), atomic_load(&g_G_line));
        return;
    }
    G_took(__LINE__);
    uint64_t captured_ns = now_ns();
    size_t n = 0;
    thr_t *t = g_all;
    for (; t && n < SNAP_MAX; t = t->all) {
        wait_row *r = &rows[n++];
        r->handle = t->handle; r->id = t->id;
        r->entry = t->entry; r->arg = t->arg;
        r->started = t->started; r->exited = t->exited;
        r->wkind = t->wkind; r->woke = t->woke;
        r->native_wait = t->native_wait; r->nw_kind = t->nw_kind;
        // tp is initialized before the thread first takes G. A published wait
        // establishes that initialization; a not-yet-started thread may race it.
        if (r->wkind || r->native_wait) r->tp = t->tp;
        if (r->wkind) { r->waddr = t->waddr; r->wkey = t->wkey; r->wtag = t->wtag; }
        if (r->nw_kind) { r->nw_obj = t->nw_obj; r->nw_lr = t->nw_lr; r->nw_ns = t->nw_ns; }
    }
    int truncated = t != NULL;
    G_UNLOCK();
    fprintf(f, "thread_wait_snapshot ns=%llu rows=%zu truncated=%d (host waits only; separate observation from guest graph/V; zero tp means not captured)\n",
            (unsigned long long)captured_ns, n, truncated);
    for (size_t i = 0; i < n; ++i) {
        const wait_row *r = &rows[i];
        uint64_t age = r->nw_kind && captured_ns >= r->nw_ns ? captured_ns - r->nw_ns : 0;
        fprintf(f, "thread_wait handle=%#x id=%llu tp=%#llx entry=%#llx arg=%#llx started=%d exited=%d wkind=%d woke=%d addr=%#llx key=%#llx tag=%#x native_depth=%d native_kind=%d native_obj=%#llx native_lr=%#llx native_age_ns=%llu\n",
                r->handle, (unsigned long long)r->id, (unsigned long long)r->tp,
                (unsigned long long)r->entry, (unsigned long long)r->arg, r->started, r->exited,
                r->wkind, r->woke, (unsigned long long)r->waddr, (unsigned long long)r->wkey,
                r->wtag, r->native_wait, r->nw_kind, (unsigned long long)r->nw_obj,
                (unsigned long long)r->nw_lr, (unsigned long long)age);
    }
    free(rows);
}
#endif
// 主线程的短等待先自旋再睡：D2R 主线程每帧约 45 次等工作线程持有的客体锁，81% 只等 10–25 µs（Redmi K50 Ultra 营地），其中大半是
// futex 睡下、唤醒与核心退出空闲的开销，而不是持锁时间。先照常登记为等待者（交接仍会选中它），放开 G，轮询自己的 woke 至多
// g_spin_ns，再照旧睡。宿主不要求就不开：DM_HLE_SPIN_US（安卓 App 设置）；只有客体主线程自旋。
// 对照：DM_HLE_SPIN_AB=N 时只在偶数个 N 秒里自旋，与引擎的 gfx-ab-toggle 同相位（单调时钟秒数 / N 为偶数 = 开）。
// Short waits of the main thread spin before they sleep. D2R's main thread waits ~45 times a frame on guest locks held by its
// job workers, 81% of them for 10–25 us (Redmi K50 Ultra camp), and most of that is the futex sleep, the wake-up and the
// core's idle exit rather than the holder. The thread registers as a waiter as before (so a handoff still picks it), releases
// G and polls its woke flag for up to g_spin_ns, then sleeps as before. Off unless the host asks: DM_HLE_SPIN_US (the Android
// app sets it); only the guest main thread spins.
// A/B: with DM_HLE_SPIN_AB=N the thread spins only in even N-second periods, in phase with the engine's gfx-ab-toggle
// (monotonic seconds / N even = on).
static uint64_t g_spin_ns; static int g_spin_init; static int64_t g_spin_ab;
static int spin_phase_on(void) {
    if (g_spin_ab <= 0) return 1;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ((ts.tv_sec / g_spin_ab) & 1) == 0;
}
static int64_t block_inner(thr_t *t, int kind, int64_t ns) {
    t->wkind = kind; t->woke = 0; t->next = g_wait; g_wait = t; t->wseq = ++g_wseq;
    if (ns == 0) { wait_unlink(t); t->wkind = 0; return R_TIMEOUT; }
#ifdef DM_GAME_ETERNAL
    t->wsince_ns = now_ns(); t->wto_ns = ns;   // [Р1 2.12] the hang watch's "since / timeout"
#endif
#ifdef DM_GAME_DOOM
    hand_leave(t);   // blocking gives the core back
#endif
    struct timespec dl;
    int det_wait = ns > 0 && dm_detclock_enabled();
    uint64_t guest_deadline = det_wait ? guest_ns() + (uint64_t)ns : 0;
    if (ns > 0 && !det_wait) { clock_gettime(CLOCK_REALTIME, &dl); dl.tv_sec += ns / 1000000000; dl.tv_nsec += ns % 1000000000;
                  if (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; } }
    if (!g_spin_init) { const char *e = getenv("DM_HLE_SPIN_US"); g_spin_ns = e ? (uint64_t)atoi(e) * 1000 : 0; e = getenv("DM_HLE_SPIN_AB"); g_spin_ab = e ? atoi(e) : 0; g_spin_init = 1; }   // under G
    if (g_spin_ns && t->handle == 0x1001 && (ns < 0 || (uint64_t)ns > g_spin_ns) && spin_phase_on()) {
        t->spinning = 1;
        G_UNLOCK();
        uint64_t end = now_ns() + g_spin_ns;
        while (!__atomic_load_n(&t->woke, __ATOMIC_ACQUIRE) && now_ns() < end) {
#if defined(__aarch64__)
            __asm__ volatile("yield");
#endif
        }
        G_LOCK();
        t->spinning = 0;
        if (t->woke) return t->wres;   // woken while spinning: wres was written under G before the waker released it
    }
    while (!t->woke) {
        int rc;
        if (det_wait) {
            uint64_t now = guest_ns();
            if (now >= guest_deadline) { wait_unlink(t); t->wkind = 0; return R_TIMEOUT; }
            (void)(guest_deadline - now);
            G_left(); rc = pthread_cond_wait(&t->cv, &G); G_took(__LINE__);
        } else { G_left(); rc = ns > 0 ? pthread_cond_timedwait(&t->cv, &G, &dl) : pthread_cond_wait(&t->cv, &G); G_took(__LINE__); }
        if (rc == ETIMEDOUT && !t->woke && (!det_wait || guest_ns() >= guest_deadline)) { wait_unlink(t); t->wkind = 0; return R_TIMEOUT; }
    }
    return t->wres;
}

// ---------- 锁 ----------
// ---------- Locks ----------
static inline uint32_t ld32(uint64_t a) { return __atomic_load_n((uint32_t *)a, __ATOMIC_SEQ_CST); }
static inline void st32(uint64_t a, uint32_t v) { __atomic_store_n((uint32_t *)a, v, __ATOMIC_SEQ_CST); }
static void sync_log(char op, uint64_t a, uint64_t b, uint32_t v, int32_t r) {   // holding G
    if (g_sync_on < 0) { const char *e = getenv("DM_SYNC_LOG"); g_sync_on = !(e && *e == '0'); }
    if (!g_sync_on) return;
    thr_t *self = pthread_getspecific(g_keythr);
    sync_ev_t *e = &g_sync[g_sync_n++ & (SYNC_RING - 1)];
    e->ns = now_ns(); e->a = a; e->b = b; e->v = v; e->r = r; e->op = op; e->tid = self ? self->handle : 0;
#ifdef DM_GAME_ETERNAL
    if (self) { __typeof__(self->hops[0]) *h = &self->hops[self->nhops++ & 15]; h->ns = e->ns; h->a = a; h->b = b; h->v = v; h->r = r; h->op = op; }   // [Р1 2.12]
#endif
}
static inline int cas32(uint64_t a, uint32_t *exp, uint32_t v) { return __atomic_compare_exchange_n((uint32_t *)a, exp, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }

// 释放 addr 处的锁：交给等在它上面的第一个线程，或清零（持 G）
// Release the lock at addr: hand it to the first thread waiting on it, or clear it to zero (holding G)
static void lock_handoff(uint64_t addr) {
    thr_t *w = pick(1, addr); int more = 0;
    if (!w) { st32(addr, 0); return; }
    for (thr_t *t = g_wait; t; t = t->next) if (t != w && t->wkind == 1 && t->waddr == addr) { more = 1; break; }
    st32(addr, w->wtag | (more ? WAITERS_BIT : 0));
    wake(w, 0);
}
// 让 t 去拿 addr 处的锁：空闲就直接拿到并唤醒，否则置等待者位并转为锁等待（持 G）
// Make t take the lock at addr: if free, it gets it directly and is woken, otherwise set the waiters bit and turn into a lock wait (holding G)
static void lock_acquire_for(thr_t *t, uint64_t addr, uint32_t tag) {
    uint32_t v = ld32(addr);
    for (;;) {
        if (v == 0) { if (cas32(addr, &v, tag)) { wake(t, 0); return; } continue; }
        if (cas32(addr, &v, v | WAITERS_BIT)) break;
    }
    t->wkind = 1; t->waddr = addr; t->wtag = tag;      // 仍在 g_wait 里，改为锁等待 | Still in g_wait, changed to a lock wait
    t->wseq = ++g_wseq;                                  // 内核把它新插进锁持有者的等待队列：同优先级排在已有锁等待者之后 | The kernel inserts it anew into the lock owner's wait queue: at equal priority it goes after the existing lock waiters
}

// ---------- 线程 ----------
// ---------- Threads ----------
extern void dm_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp);   // entry.S
uint32_t (*dm_thread_tick_fn)(void);   // 取当前游戏拍；diag.c 初始化时登记（单测不登记，拍号记 0） | Gets the current game tick; registered when diag.c initializes (unit tests do not register it, the tick number is recorded as 0)
void crash_thread_init(void);
void guest_thread_init(void);   // thread.c：每线程 TSD 槽（门、x18、TLS、TLR）唯一设置点 | thread.c: the single place that sets the per-thread TSD slots (gate, x18, TLS, TLR)
// [DOOM] Host timer slack for guest threads: Android's default 50 us slack turns the short sleeps of the yield back-off, same-core
// handoffs and spin waits (10-250 us) into ~100-300 us, so a job-system wait that polls woke up to a quarter millisecond late
// ~90 times a frame. DM_TIMERSLACK_NS (default 1000; 0 keeps the system default).
static void guest_timer_slack(void) {
#if defined(__linux__) && defined(PR_SET_TIMERSLACK)
    static long slack = -1;
    if (slack < 0) { const char *e = getenv("DM_TIMERSLACK_NS"); slack = e ? atol(e) : 1000; }
    if (slack > 0) prctl(PR_SET_TIMERSLACK, (unsigned long)slack, 0, 0, 0);
#endif
}
#ifdef DM_GAME_ETERNAL
// [ETERNAL route B 1.1 27.11] host/hle_etr_vkn_direct.c (weak: the host tests link this file alone)
int etr_vkn_direct_threads(void) __attribute__((weak));
size_t etr_vkn_direct_stack_size(uint64_t guest) __attribute__((weak));
int etr_vkn_direct_adopt_self(uint64_t guest, int main_thread) __attribute__((weak));
uint64_t dm_svc_stack_size(uint64_t top) __attribute__((weak));   // hle_svc.c
static int direct_threads(void) { return etr_vkn_direct_threads && etr_vkn_direct_stack_size && etr_vkn_direct_adopt_self && etr_vkn_direct_threads(); }
#endif
static void thr_self_name(thr_t *t, int note);   // [0.5 27.11]
static void *thread_main(void *p) {
    thr_t *t = p;
    pthread_setspecific(g_keythr, t);
    guest_timer_slack();
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    qos_class_t qc = QOS_CLASS_UNSPECIFIED; int rp = 0;
    pthread_get_qos_class_np(pthread_self(), &qc, &rp); t->qos = (uint32_t)qc;
    t->mport = pthread_mach_thread_np(pthread_self());
    crash_thread_init();
    guest_thread_init();
    t->tp = (uint64_t)(uintptr_t)__builtin_thread_pointer();
    G_LOCK(); while (!t->started) pthread_cond_wait(&t->cv, &G);
#ifdef DM_GAME_ETERNAL
#ifdef DM_CS2
    if (g_csched == 2) cs2_thread_init();
#endif
    core_request(t);
#endif
    G_UNLOCK();
    thr_self_name(t, 1);   // [0.5 27.11] (nn::os names a thread between CreateThread and StartThread: the name is there now)
#if defined(DM_GAME_ETERNAL) && defined(__aarch64__)
    if (t->own_stack) {   // [1.1 27.11] the guest runs on this pthread stack, below this frame (thread_main never returns); the game's stack stays unused
        etr_vkn_direct_adopt_self(t->own_stack == ~0ull ? 0 : t->own_stack, 0);
        uintptr_t sp; __asm__ volatile("mov %0, sp" : "=r"(sp));
        dm_thread_enter(t->entry, t->arg, (sp - 256) & ~(uintptr_t)15);
    }
#endif
#if defined(__aarch64__)
    // [DOOM] issues #12/#20: remember where this pthread's own 1 MiB stack stands before leaving it for the guest stack. Nothing
    // below this sp is live once dm_thread_enter has switched (thread_main never resumes), so thread_exit can run the host-side
    // teardown there instead of on the guest's small stack
    { uint64_t hsp; __asm__ volatile("mov %0, sp" : "=r"(hsp)); t->host_sp = hsp; }
#endif
    dm_thread_enter(t->entry, t->arg, t->stack_top);   // 不返回：客体须经 ExitThread 退出 | Does not return: the guest must exit through ExitThread
    die("客体线程入口返回");
}
static void thr_free(thr_t *t) {   // 持 G；从全部线程链摘下并释放 | Holding G; unlink from the all-threads chain and free
    for (thr_t **p = &g_all; *p; p = &(*p)->all) if (*p == t) { *p = t->all; break; }
    for (thr_t *u = g_all; u; u = u->all)   // no handoff entry may point at the freed object (note_runnable reads the waker's epoch)
        for (int i = 0; i < u->nhand; ) if (u->hand[i].by == t) u->hand[i] = u->hand[--u->nhand]; else i++;
    pthread_cond_destroy(&t->cv); free(t);
}
static const char *thr_name(thr_t *t, char *buf, size_t n);
static void wake_sync_waiters_obj(const void *obj);
// [DOOM] issues #12/#20 (Samsung S23+, Android 17): pthread_exit used to run on the guest thread's own stack, which Horizon code
// sizes small because the real kernel runs SVCs on a kernel stack. bionic's thread teardown there (key destructors, stack unmap)
// ran into the guard page below it: SIGSEGV at pc=libc.so+0x8ac44 with the fault address next to sp, backtrace svc_dispatch ->
// gate_dispatch -> the bl pthread_exit in svc_thread. thread_exit now switches to the saved host pthread stack (host_sp) first and
// does the whole teardown there; nothing on the guest stack (the dm_gate frame, the SVC regs) is used again. The guest may
// also free or reuse that stack as soon as it sees the thread exited, which used to race with pthread_exit still running on it.
// x18 (bionic's shadow call stack) is the host's: the gate never loads the guest's x18, so it stays valid across the switch.
extern void dm_call_on_stack(uint64_t sp, void (*fn)(void *), void *arg) __attribute__((noreturn));   // entry.S
static void thread_exit_body(void *p) __attribute__((noreturn));
static void thread_exit(thr_t *t) {
    uint64_t hsp = t->host_sp;   // t stays valid here: it is freed only once it is both exited and closed
    if (hsp) dm_call_on_stack(hsp, thread_exit_body, t);
    thread_exit_body(t);         // no saved host stack (the main thread runs on its host stack anyway)
}
static void thread_exit_body(void *p) {
    thr_t *t = p;
    t->exit_ns = now_ns(); t->exit_tick = dm_thread_tick_fn ? dm_thread_tick_fn() : 0;
    // 这里不打日志：退出发生在客体线程自己的栈上（有的只有十几 KiB），带浮点的 printf 会把栈撑爆（真机冒烟：LibcurlResolver 退出时 SIGBUS，回溯 fprintf → __dtoa）。时刻只记下来，现场导出时再打
    // No logging here: the exit happens on the guest thread's own stack (some are only a dozen or so KiB), and a printf with floating point would blow the stack (real-device smoke test: SIGBUS when LibcurlResolver exits, backtrace fprintf → __dtoa). Only the time is recorded, and it is printed later in the state dump
    { void pc_note(const char *, int, const char *, ...); if (t->host_sp) pc_note("thread-exit-hoststack", 1, "guest threads exit on their host pthread stack, first %#x; HLE-06", t->handle); }   // [pc] on the host stack here
    G_LOCK();
    t->exited = 1;
#ifdef DM_GAME_ETERNAL
    if (csched_on()) core_release(t); else vcore_leave(t);
#endif
#ifdef DM_GAME_DOOM
    wake_sync_waiters_obj(t);   // waiters holding this thread's handle re-check
#else
    for (thr_t *w = g_wait; w; ) { thr_t *n = w->next; if (w->wkind == 4) wake(w, -1); w = n; }   // 同步等待者重查 | Synchronization waiters re-check
#endif
    pthread_setspecific(g_keythr, NULL);
    if (t->closed) thr_free(t);
    G_UNLOCK();
    pthread_exit(NULL);
}
void dm_thread_returned(void) { die("客体线程入口函数返回（Horizon 要求 ExitThread）"); }

// 主线程登记，返回其句柄（交给 nnosInitialize 作主线程句柄）
// Register the main thread and return its handle (passed to nnosInitialize as the main thread handle)
uint32_t svc_thread_main_init(void) {
    pthread_key_create(&g_keythr, NULL);
    guest_timer_slack();
    thr_t *t = calloc(1, sizeof *t);
    pthread_cond_init(&t->cv, NULL);
    t->started = 1; t->prio = 44; t->core = 0; t->mask = 7; t->pt = pthread_self(); t->mport = pthread_mach_thread_np(t->pt);
    t->vcore = t->vlast = -1; t->tp = (uint64_t)(uintptr_t)__builtin_thread_pointer();
    G_LOCK(); t->handle = h_new(O_THREAD, t); t->id = g_next_id++; t->all = g_all; g_all = t;
#ifdef DM_GAME_ETERNAL
    core_request(t);
#endif
    G_UNLOCK();
    pthread_setspecific(g_keythr, t);
#ifdef DM_CS2
    if (g_csched == 2) { crash_thread_init(); cs2_thread_init(); }   // the preemption handler runs on the alternate stack
#endif
#ifdef DM_GAME_ETERNAL
    if (direct_threads()) etr_vkn_direct_adopt_self(0, 1);   // [1.1 27.11] the guest main thread's own host stack (8 MiB, the front end's thread)
#endif
    qos_class_t qc = QOS_CLASS_UNSPECIFIED; int rp = 0;
    pthread_get_qos_class_np(pthread_self(), &qc, &rp); t->qos = (uint32_t)qc;
    return t->handle;
}

static uint64_t g_main_yield_n, g_main_yield_ns;   // 只有客体主线程写；诊断行在同一线程读 | Written only by the guest main thread; the diagnostic line reads it on the same thread
void dm_main_yield_stats(uint64_t *n, uint64_t *ns) { *n = g_main_yield_n; *ns = g_main_yield_ns; }
uint32_t dm_guest_work_qos(unsigned *count) {
    uint32_t qos = QOS_CLASS_UNSPECIFIED; unsigned n = 0;
    G_LOCK();
    for (thr_t *t = g_all; t; t = t->all) {
        if (t->handle == 0x1001) continue;
        if (!n) qos = t->qos; else if (qos != t->qos) qos = UINT32_MAX;
        n++;
    }
    G_UNLOCK();
    if (count) *count = n;
    return qos;
}

// ---------- 同步对象 ----------
// ---------- Synchronization objects ----------
static int sig_obj(uint32_t h, int *bad) {    // 1=已触发（持 G） | 1 = signaled (holding G)
    unsigned i = h - 0x1000;
    if (h == H_CUR_THREAD) return 0;
    if (i == 0 || i >= MAX_H) { *bad = 1; return 0; }
    switch (g_h[i].type) {
    case O_THREAD: return ((thr_t *)g_h[i].obj)->exited;
    case O_EVENT_R: return ((event_t *)g_h[i].obj)->signaled;
    default: *bad = 1; return 0;
    }
}
static void wake_sync_waiters(void) {
    for (thr_t *w = g_wait; w; ) { thr_t *n = w->next; if (w->wkind == 4) wake(w, -1); w = n; }
}
// [DOOM] A synchronization object became signaled (an event, or a thread that exited): wake only the WaitSynchronization waiters
// whose handle set holds it (holding G). Waking every waiter on every signal made each re-check and sleep again
static void wake_sync_waiters_obj(const void *obj) {
    for (thr_t *w = g_wait; w; ) { thr_t *n = w->next;
        if (w->wkind == 4) { int hit = !w->whs;
            for (int i = 0; i < w->whn && !hit; i++) { unsigned k = w->whs[i] - 0x1000; hit = k > 0 && k < MAX_H && g_h[k].obj == obj; }
            if (hit) wake(w, -1); }
        w = n; }
}
#ifdef DM_GAME_DOOM
#define WAKE_SYNC(obj) wake_sync_waiters_obj(obj)
#else
#define WAKE_SYNC(obj) ((void)(obj), wake_sync_waiters())
#endif

static int64_t now_mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000000000ll + ts.tv_nsec; }
void dm_guest_clock_advanced(void) {
    if (!dm_detclock_enabled()) return;
    G_LOCK();
    for (thr_t *t = g_wait; t; t = t->next) if (t->wkind) pthread_cond_signal(&t->cv);
    G_UNLOCK();
}

// 处理线程 / 同步类 SVC；返回 1 = 已处理
// Handle thread / synchronization SVCs; returns 1 = handled
static const char *thr_name_at(uint64_t arg, uint32_t handle, char *nb, size_t n);   // [Р1 2.12] by the copied fields (the hang watch's rows)
static const char *thr_name(thr_t *t, char *nb, size_t n) { return thr_name_at(t->arg, t->handle, nb, n); }
static const char *thr_name_at(uint64_t arg, uint32_t handle, char *nb, size_t n) {   // SDK ThreadType+0x1a0 = 名字指针 | SDK ThreadType+0x1a0 = name pointer
    if (!arg) return handle == 0x1001 ? "主线程" : "?";
    uint64_t np = 0; vm_size_t got = 0;
    if (vm_read_overwrite(mach_task_self(), arg + THR_NAME_OFF, 8, (vm_address_t)&np, &got) || !np) return "?";
    // [0.5 27.11] page by page: a name near the end of its mapping used to fail whole (the read wanted all n - 1 bytes)
    size_t have = 0;
    while (have < n - 1) {
        size_t want = n - 1 - have; const uint64_t at = np + have, pe = (at | 4095) + 1;
        if (want > pe - at) want = (size_t)(pe - at);
        if (vm_read_overwrite(mach_task_self(), at, want, (vm_address_t)(nb + have), &got)) break;
        const int end = memchr(nb + have, 0, want) != NULL;
        have += want;
        if (end) break;
    }
    if (!have) return "?";
    nb[have] = 0; return nb;
}
// [0.5 27.11] the calling thread's host name after its guest name (hle_thread_name.h). Only the thread itself renames itself (no /proc
// write, no race on comm). note = log the change: host stacks only (thread_main); the SVC path may run on a guest stack of a dozen KiB
static void thr_self_name(thr_t *t, int note) {
    char nb[48], comm[16]; nb[0] = 0;
    const char *gn = thr_name(t, nb, sizeof nb);
    dm_thread_comm(gn, t->handle, t->prio, t->core, comm);
    if (!strcmp(comm, t->comm)) return;
#if defined(__linux__)
    prctl(PR_SET_NAME, comm, 0, 0, 0);
#elif defined(__APPLE__)
    pthread_setname_np(comm);
#endif
    if (note) LOG("[dm] thread %#x: host name \"%s\" (was \"%s\"; guest name \"%s\", priority %d, core %d)", t->handle, comm, t->comm, gn, t->prio, t->core);
    memcpy(t->comm, comm, sizeof comm);
}
// 全部活着的客体线程（采样器 DM_SAMPLE=毫秒:* 用）：把 pthread 填进 out，返回个数
// All live guest threads (used by the sampler DM_SAMPLE=ms:*): fill the pthreads into out, return the count
// The game's live threads for the 96-thread application limit (svcGetInfo 24, FreeThreadCount); host-created helpers do not count
int thr_limit_used(void) {
    int n = 0;
    G_LOCK();
    for (thr_t *t = g_all; t; t = t->all) n += !t->exited && !t->host_owned;
    G_UNLOCK();
    return n;
}
int thr_list(pthread_t *out, int max) {
    int n = 0;
    G_LOCK();
    for (thr_t *t = g_all; t && n < max; t = t->all) if (!t->exited && t->started) out[n++] = t->pt;
    G_UNLOCK();
    return n;
}
// 浸泡读数（DM_SOAK）：句柄表占用、存活客体线程、线程对象总数（含已退出未释放）
// Soak readings (DM_SOAK): handle table usage, live guest threads, total thread objects (including exited but not yet freed)
void thr_counts(int *handles, int *live, int *objs) {
    int nh = 0, nl = 0, no = 0;
    G_LOCK();
    for (int i = 1; i < MAX_H; i++) nh += g_h[i].type != O_FREE;
    for (thr_t *t = g_all; t; t = t->all) { no++; nl += t->started && !t->exited; }
    G_UNLOCK();
    *handles = nh; *live = nl; *objs = no;
}
// 按 pthread 取客体线程名（按线程 CPU 采样 DM_THRCPU 用，memstat.m）：不是客体线程返回 0
// Get the guest thread name by pthread (used by per-thread CPU sampling DM_THRCPU, memstat.m): returns 0 if not a guest thread
int thr_name_of(pthread_t pt, char *out, size_t n) {
    int ok = 0; char nb[64];
    G_LOCK();
    for (thr_t *t = g_all; t; t = t->all) if (t->pt == pt && !t->exited) { snprintf(out, n, "%#x %s", t->handle, thr_name(t, nb, sizeof nb)); ok = 1; break; }
    G_UNLOCK();
    return ok;
}
uint32_t thr_cur_handle(void) { thr_t *t = pthread_getspecific(g_keythr); return t ? t->handle : 0; }   // 只读 TSD，信号处理里可用 | Only reads TSD, usable in a signal handler
// 按线程名找活着的客体线程（采样器用）；找不到返回 0
// Find a live guest thread by thread name (used by the sampler); returns 0 if not found
int thr_find_by_name(const char *name, pthread_t *out) {
    char nb[32]; int ok = 0;
    G_LOCK();
    for (thr_t *t = g_all; t; t = t->all) if (!t->exited && !strcmp(thr_name(t, nb, sizeof nb), name)) { *out = t->pt; ok = 1; break; }
    G_UNLOCK();
    return ok;
}
// 现场导出（看门狗 / 崩溃时由 crash.c 调；只读、不取锁）：每个客体线程在等什么、最近一次 SVC 从哪发出
// 现场导出时取别的客体线程的回溯：暂停 → 读寄存器 → 沿帧指针链走（客体与门块都保持 x29 链）→ 恢复；只打 main / sdk 帧
// State dump (called from crash.c on watchdog / crash; read-only, takes no lock): what each guest thread is waiting on and where its most recent SVC was issued from
// During a state dump, take the backtrace of other guest threads: suspend → read registers → walk the frame pointer chain (both guest code and gate blocks keep the x29 chain) → resume; only main / sdk frames are printed
static void thr_bt(thr_t *t) {
    // [from DOOM 2016 port] The dumping thread itself (the on-demand dump runs inside nvnQueuePresentTexture on whichever guest thread presents):
    // it cannot suspend itself, so walk its own x29 chain from here -- host frames first, then the guest frames that called the
    // HLE. Without this the presenting thread had no backtrace at all (the yellow-screen hang: the main thread presenting from
    // idRenderSystemLocal::EmergencyRender showed only "running/not waiting").
    if (t->mport && !t->exited && t->mport == mach_thread_self()) {
        char line[1024]; int p = snprintf(line, sizeof line, "[dm]   %#x 回溯（导出线程自身）:", t->handle), nf = 0;
        uint64_t fp = (uint64_t)__builtin_frame_address(0);
        for (int k = 0; k < 96 && fp && !(fp & 7) && nf < 24 && p < (int)sizeof line - 40; k++) {
            uint64_t fr[2]; vm_size_t g2 = 0;
            if (vm_read_overwrite(mach_task_self(), fp, 16, (vm_address_t)fr, &g2) || g2 != 16) break;
            module_t *m = module_of((void *)fr[1]);
            if (m) { p += snprintf(line + p, sizeof line - p, " %s+%#llx", m->name, fr[1] - (uint64_t)m->base); nf++; }
            if (fr[0] <= fp) break;
            fp = fr[0];
        }
        fprintf(stderr, "%s\n", line);
        return;
    }
    if (!t->mport || t->exited) return;
    if (thread_suspend(t->mport) != KERN_SUCCESS) return;
    arm_thread_state64_t st; mach_msg_type_number_t n = ARM_THREAD_STATE64_COUNT;
    if (thread_get_state(t->mport, ARM_THREAD_STATE64, (thread_state_t)&st, &n) == KERN_SUCCESS) {
        // 没在等系统调用的线程（在跑客体代码，可能在空转等一个条件）：打被调用者保存寄存器 x19–x28，以及 x19 / x20 指向的内存各 128 字节。
        // 偶发「进局后不出帧」现场：主线程在作业池的「边帮忙边等」（main+0x14f08d8）里空转，x19 = 等待对象、x20 = 作业池——有这些才能看出它在等哪一批、未完成计数是几
        // Threads not waiting in a system call (running guest code, possibly spinning on a condition): print the callee-saved registers x19–x28, plus 128 bytes of the memory pointed to by each of x19 / x20.
        // The state seen in the occasional "no frames after entering a run": the main thread spins in the job pool's "help while waiting" (main+0x14f08d8), x19 = wait object, x20 = job pool -- only with these can one tell which batch it is waiting for and what the unfinished count is
        if (t->wkind == 0) { char rl[400]; int q = snprintf(rl, sizeof rl, "[dm]   %#x 寄存器 pc=", t->handle); uint64_t pc = __darwin_arm_thread_state64_get_pc(st); module_t *pm = module_of((void *)pc);
            q += pm ? snprintf(rl + q, sizeof rl - q, "%s+%#llx", pm->name, pc - (uint64_t)pm->base) : snprintf(rl + q, sizeof rl - q, "%#llx", pc);
            for (int i = 19; i <= 28; i++) q += snprintf(rl + q, sizeof rl - q, " x%d=%#llx", i, st.__x[i]);
            fprintf(stderr, "%s\n", rl);
            for (int i = 19; i <= 20; i++) { uint8_t raw[128]; vm_size_t g = 0; uint64_t a = st.__x[i];
                if (a < 0x100000000ull || vm_read_overwrite(mach_task_self(), a, sizeof raw, (vm_address_t)raw, &g) || g != sizeof raw) continue;
                char hx[420]; int h = 0; for (int k = 0; k < 128; k += 4) h += snprintf(hx + h, sizeof hx - h, "%08x ", *(uint32_t *)(raw + k));
                uint64_t vt = *(uint64_t *)raw; module_t *vm_ = module_of((void *)vt); char vs[64] = ""; if (vm_) snprintf(vs, sizeof vs, "（首 8 字节 = %s+%#llx）", vm_->name, vt - (uint64_t)vm_->base);
                fprintf(stderr, "[dm]   %#x x%d → %#llx 起 128 字节%s: %s\n", t->handle, i, a, vs, hx); } }
        uint64_t fp = __darwin_arm_thread_state64_get_fp(st), lr = __darwin_arm_thread_state64_get_lr(st);
        // 在跑客体代码的线程：栈顶往上 1 KiB 原样打出来（外层各帧保存的寄存器在里面，事后能找回等待对象、资源地址）
        // Threads running guest code: print the 1 KiB above the stack top as is (the registers saved by the outer frames are in there, so the wait object and resource address can be recovered afterwards)
        if (t->wkind == 0 && module_of((void *)__darwin_arm_thread_state64_get_pc(st))) { uint64_t sp = __darwin_arm_thread_state64_get_sp(st), stk[128]; vm_size_t g = 0;   // pc 在客体模块里才打：在睡眠 / 让出里的线程 pc 在系统库，栈没看头 | Printed only if pc is inside a guest module: a thread in sleep / yield has its pc in a system library, and the stack is not worth looking at
            if (sp > 0x100000000ull && !vm_read_overwrite(mach_task_self(), sp, sizeof stk, (vm_address_t)stk, &g) && g == sizeof stk)
                for (int r = 0; r < 128; r += 8) fprintf(stderr, "[dm]   %#x 栈 sp+%#05x: %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx\n", t->handle, r * 8,
                        stk[r], stk[r + 1], stk[r + 2], stk[r + 3], stk[r + 4], stk[r + 5], stk[r + 6], stk[r + 7]); }
        char line[1024]; int p = snprintf(line, sizeof line, "[dm]   %#x 回溯:", t->handle), nf = 0; uint64_t wait_fp = 0;
        for (int k = 0; k < 64 && fp && nf < 20 && p < (int)sizeof line - 40; k++) {
            module_t *m = module_of((void *)lr);
            if (m) { p += snprintf(line + p, sizeof line - p, " %s+%#llx", m->name, lr - (uint64_t)m->base); nf++; }
#ifdef DM_GAME_ETERNAL
            else {   // [ETERNAL] host frames too (a guest thread blocked inside an NVN / HLE call on its big host stack): libdm.so+offset
                Dl_info di; uint64_t a = lr & 0x0000FFFFFFFFFFFFull;   // strip pointer-authentication bits
                if (a && dladdr((void *)a, &di) && di.dli_fname && strstr(di.dli_fname, "libdm")) { p += snprintf(line + p, sizeof line - p, " libdm.so+%#llx", (unsigned long long)(a - (uint64_t)di.dli_fbase)); nf++; }
            }
#endif
            uint64_t fr[2]; vm_size_t g2 = 0;
            if (vm_read_overwrite(mach_task_self(), fp, 16, (vm_address_t)fr, &g2) || g2 != 16 || fr[0] <= fp) break;
#ifndef DM_GAME_DOOM   // [DOOM] D2R job-pool wait diagnostics (main+0x132db30 / 0x14f08d8): wait_fp stays 0, the whole dump block is skipped
            if (m && !strcmp(m->name, "main") && lr - (uint64_t)m->base == 0x132db30) wait_fp = fp;   // 返回点在资源等待函数 main+0x132d988 里（它调作业池「边帮忙边等」之后）：此刻的帧指针就是它自己的 | The return point is inside the resource wait function main+0x132d988 (after it calls the job pool's "help while waiting"): the frame pointer at this moment is its own
#endif
            fp = fr[0]; lr = fr[1];
        }
        fprintf(stderr, "%s\n", line);
        // 资源等待函数 main+0x132d988（序言 sub sp,#0x50 … add x29,sp,#0x40）在自己栈底摆等待对象 {虚表, 指向事件指针的指针}（0x132db14 stp x8,x23,[sp]），
        // 所以等待对象 = 它的帧指针 −0x40；所指 −0x10 = 资源等待对象 {+0 在途作业, +8 互斥锁指针, +0x10 事件指针}。按返回点 0x132db30 定位，与线程此刻停在等待循环的哪一条指令无关。
        // 旧写法按 0x14f0934 取「上一帧」取错一层，把资源等待对象当成等待对象读，「在途作业 为空」「事件 / 锁 读不到」都是错读
        // The resource wait function main+0x132d988 (prologue sub sp,#0x50 … add x29,sp,#0x40) places the wait object {vtable, pointer to the event pointer} at the bottom of its own stack (0x132db14 stp x8,x23,[sp]),
        // so the wait object = its frame pointer −0x40; what that points to, −0x10 = the resource wait object {+0 in-flight job, +8 mutex pointer, +0x10 event pointer}. It is located by the return point 0x132db30, regardless of which instruction of the wait loop the thread is stopped on right now.
        // The old code took "the previous frame" based on 0x14f0934 and was off by one level, reading the resource wait object as the wait object; 「在途作业 为空」(in-flight job is null) and 「事件 / 锁 读不到」(event / lock unreadable) were both misreads
        if (wait_fp) { uint64_t wo[2] = {0, 0}, res[3] = {0, 0, 0}, wjob = 0; vm_size_t g = 0;
            #define RD(addr, buf) ((addr) > 0x100000000ull && !vm_read_overwrite(mach_task_self(), (addr), sizeof(buf), (vm_address_t)(buf), &g) && g == sizeof(buf))
            #define HEX(tag, addr, nbytes) { uint32_t raw[32]; vm_size_t gg = 0; if ((addr) > 0x100000000ull && !vm_read_overwrite(mach_task_self(), (addr), (nbytes), (vm_address_t)raw, &gg) && gg == (nbytes)) { \
                char hx[300]; int h = 0; for (unsigned q = 0; q < (nbytes) / 4; q++) h += snprintf(hx + h, sizeof hx - h, "%08x ", raw[q]); fprintf(stderr, "[dm]   %#x 作业池等待：%s %#llx: %s\n", t->handle, tag, (unsigned long long)(addr), hx); } \
                else fprintf(stderr, "[dm]   %#x 作业池等待：%s %#llx 读不到\n", t->handle, tag, (unsigned long long)(addr)); }
            if (RD(wait_fp - 0x40, wo)) { module_t *vm_ = module_of((void *)wo[0]);
                fprintf(stderr, "[dm]   %#x 作业池等待：等待对象 %#llx 虚表 %s+%#llx（应为 main+0x20f2408），所指 %#llx\n", t->handle, (unsigned long long)(wait_fp - 0x40), vm_ ? vm_->name : "?", vm_ ? wo[0] - (uint64_t)vm_->base : wo[0], wo[1]);
                if (RD(wo[1] - 0x10, res)) {
                    fprintf(stderr, "[dm]   %#x 作业池等待：资源等待对象 %#llx：在途作业 %#llx（%s）、互斥锁 %#llx、事件 %#llx。判别：在途作业为空 = 信号已被某次等待消费；非空且事件未置位 = 完成信号没来；事件已置位 = 等待循环的问题\n",
                            t->handle, (unsigned long long)(wo[1] - 0x10), res[0], res[0] ? "非空" : "为空", res[1], res[2]);
                    HEX("事件本体 64 字节", res[2], 64);
                    HEX("互斥锁本体 32 字节（+8 重入计数、+0x10 持有线程对象、+0x18 锁字 = 持有者句柄）", res[1], 32);
                    // 作业对象（提交函数 main+0x147f154 填的）：+0x10 标志（取作业时按线程类别掩码过滤，0xeda190 / 0xdf8fac）、+0x20 队列里的下一个、+0x30 起依赖表（低 31 位 = 个数）、+0x60 资源、+0x68 指向事件指针的指针
                    // Job object (filled by the submit function main+0x147f154): +0x10 flags (filtered by a per-thread-class mask when taking a job, 0xeda190 / 0xdf8fac), +0x20 next in the queue, dependency table from +0x30 (low 31 bits = count), +0x60 resource, +0x68 pointer to the event pointer
                    if (res[0]) { HEX("在途作业对象 +0 起 128 字节", res[0], 128); HEX("在途作业对象 +0x80 起 128 字节", res[0] + 0x80, 128); } wjob = res[0]; } }
            // 作业池：线程正停在等待循环 main+0x14f08d8 自己的指令上时 x20 就是它；停在它调出去的函数里时 x20 不可信，不打
            // Job pool: when the thread is stopped on an instruction of the wait loop main+0x14f08d8 itself, x20 is the pool; when it is stopped in a function called from it, x20 cannot be trusted and is not printed
            { uint64_t pc = __darwin_arm_thread_state64_get_pc(st); module_t *pm = module_of((void *)pc); uint64_t off = pm && !strcmp(pm->name, "main") ? pc - (uint64_t)pm->base : 0;
              // 队列（0xeda190）：{+0 尾, +8 头, +0x10 个数, +0x18 锁}，节点 +0x10 标志、+0x20 下一个。顺着头走最多 8 个，看被等的作业在不在这个池里
              // Queue (0xeda190): {+0 tail, +8 head, +0x10 count, +0x18 lock}, node +0x10 flags, +0x20 next. Walk from the head for at most 8 nodes to see whether the awaited job is in this pool
              if (off >= 0x14f0900 && off < 0x14f09b8) { uint64_t qa = st.__x[20] + 0x410, nd = 0; HEX("作业队列头（池 = x20，+0x410 起 32 字节）", qa, 32); int in = 0, cnt = 0;
                  if (RD(qa + 8, &nd)) for (; nd && cnt < 8; cnt++) { uint64_t nb[5] = {0}; if (!RD(nd, nb)) break; fprintf(stderr, "[dm]   %#x 作业池等待：  队列第 %d 个 %#llx 标志 %#x%s\n", t->handle, cnt, (unsigned long long)nd, (uint32_t)nb[2], nd == wjob ? "（就是被等的作业）" : ""); in |= nd == wjob; nd = nb[4]; }
                  fprintf(stderr, "[dm]   %#x 作业池等待：被等的作业%s x20 这个池的队列前 %d 个里\n", t->handle, in ? "在" : "不在", cnt); }
              else fprintf(stderr, "[dm]   %#x 作业池等待：线程不在等待循环自己的指令上，作业池没取\n", t->handle); }
            #undef RD
            #undef HEX
        }
    }
    thread_resume(t->mport);
}
static void sync_log_dump(void) {
    if (!g_sync_n) return;
    uint64_t n = g_sync_n, lo = n > SYNC_RING ? n - SYNC_RING : 0, t_end = g_sync[(n - 1) & (SYNC_RING - 1)].ns;
    uint64_t want[64]; int nw = 0;
    for (thr_t *t = g_wait; t && nw < 62; t = t->next) { if (t->wkind == 2) want[nw++] = t->wkey; if (t->wkind == 1 || t->wkind == 2) want[nw++] = t->waddr; }
    fprintf(stderr, "[dm] sync history: %llu ops, ring %d; per blocked address the last 24 (op: L/l lock enter/exit, U unlock, W/w cv wait enter/exit, S signal (r = woken | left<<16), K wake (v = woken thread); ms before the last op)\n", (unsigned long long)n, SYNC_RING);
    for (int i = 0; i < nw; i++) {
        int dup = 0; for (int j = 0; j < i; j++) dup |= want[j] == want[i]; if (dup || !want[i]) continue;
        fprintf(stderr, "[dm] sync @%#llx:\n", (unsigned long long)want[i]); int c = 0;
        for (uint64_t k = n; k > lo && c < 24; k--) { sync_ev_t *e = &g_sync[(k - 1) & (SYNC_RING - 1)];
            if (e->a != want[i] && e->b != want[i]) continue; c++;
            fprintf(stderr, "[dm]   -%.3f ms %#x %c a=%#llx b=%#llx v=%#x r=%d\n", (t_end - e->ns) / 1e6, e->tid, e->op, (unsigned long long)e->a, (unsigned long long)e->b, e->v, e->r); }
    }
    fprintf(stderr, "[dm] sync last 40:\n");
    for (uint64_t k = n; k > lo && k + 40 > n; k--) { sync_ev_t *e = &g_sync[(k - 1) & (SYNC_RING - 1)];
        fprintf(stderr, "[dm]   -%.3f ms %#x %c a=%#llx b=%#llx v=%#x r=%d\n", (t_end - e->ns) / 1e6, e->tid, e->op, (unsigned long long)e->a, (unsigned long long)e->b, e->v, e->r); }
}
void dm_jobtrace_dump(uint64_t (*want)[2], int nwant);
void svc_thread_dump(void) {
    static const char *kinds[] = {"运行/未在等", "锁", "条件变量", "地址", "同步对象"};
    sync_log_dump();
#ifdef DM_GAME_ETERNAL
    {   uint64_t want[64][2]; int nw = 0;   // the semaphores (SemaphoreType = cv wait key - 0x20, from the trace) of the threads blocked in a cv wait
        for (thr_t *t = g_all; t && nw < 64; t = t->all) if (t->wkind == 2) { want[nw][0] = t->wkey - 0x20; want[nw][1] = t->handle; nw++; }
        for (thr_t *t = g_all; t && nw < 64; t = t->all) if (t->nw_kind == 3) { want[nw][0] = t->nw_obj; want[nw][1] = t->handle; nw++; }   // DM_NATIVE_OS semaphore waits
        dm_jobtrace_dump(want, nw);
        void dm_nativeos_dump(const uint64_t *, const uint32_t *, int) __attribute__((weak));
        if (dm_nativeos_dump) { uint64_t no[64]; uint32_t nt[64]; int nn = 0;   // DM_NATIVE_OS: the objects native waiters sleep on
            for (thr_t *t = g_all; t && nn < 64; t = t->all) if (t->nw_kind > 0 && t->nw_kind < 7 && !t->exited) { no[nn] = t->nw_obj; nt[nn] = t->handle; nn++; }
            dm_nativeos_dump(no, nt, nn); }
        for (thr_t *t = g_all; t; t = t->all) fprintf(stderr, "[dm] thread %#x tp=%#llx\n", t->handle, (unsigned long long)t->tp); }
#endif
    int nh = 0; for (int i = 1; i < MAX_H; i++) nh += g_h[i].type != O_FREE;
    fprintf(stderr, "[dm] 句柄表占用 %d / %d，累计建线程 %llu\n", nh, MAX_H, g_next_id - 0x51);
#ifdef DM_GAME_DOOM
    { void dm_handoff_stats(uint64_t *, uint64_t *); uint64_t hn, hns; dm_handoff_stats(&hn, &hns); fprintf(stderr, "[dm] same-core handoffs %llu, total %.1f ms\n", (unsigned long long)hn, hns / 1e6); }
#endif
#ifdef DM_GAME_ETERNAL
    if (g_csched > 0) {   // [ETERNAL] emulated cores: per core its owners (several only after a safety-net run) and the threads waiting for it
        uint64_t nowc = now_ns();
        for (int c = 0; c < 4; c++) {
            char ln[1024]; int p = snprintf(ln, sizeof ln, "[dm] core %d (DM_CORE_SCHED=%d, holders %d): owner", c, g_csched, g_vrun[c]);
            for (thr_t *t = g_all; t && p < (int)sizeof ln - 64; t = t->all) if (!t->exited && t->vcore == c)
                p += snprintf(ln + p, sizeof ln - p, " %#x(p%d%s)", t->handle, t->prio, t->preempt ? ",preempt asked" : "");
            p += snprintf(ln + p, sizeof ln - p, "; waiters");
            for (thr_t *t = g_all; t && p < (int)sizeof ln - 64; t = t->all) if (!t->exited && t->core_wait && (core_mask_of(t) >> c & 1))
                p += snprintf(ln + p, sizeof ln - p, " %#x(p%d,%.2fms%s)", t->handle, t->prio, (nowc - t->core_want_ns) / 1e6,
#ifdef DM_CS2
                              t->core_park ? ",parked" : ""
#else
                              ""
#endif
                              );
            fprintf(stderr, "%s\n", ln);
        }
    }
#endif
    for (thr_t *t = g_all; t; t = t->all) {
        module_t *m = module_of((void *)t->last_lr);
        // 线程名：SDK ThreadType+0x1a0 是名字指针（ThreadManager::SetInitialThreadNameUnsafe 0x34a2a4）；CreateThread 的 x2 = ThreadType*
        // Thread name: SDK ThreadType+0x1a0 is the name pointer (ThreadManager::SetInitialThreadNameUnsafe 0x34a2a4); x2 of CreateThread = ThreadType*
        char nb[32]; const char *nm = thr_name(t, nb, sizeof nb);
        double cpu = -1;
        if (t->mport && !t->exited) { thread_basic_info_data_t bi; mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
            if (thread_info(t->mport, THREAD_BASIC_INFO, (thread_info_t)&bi, &n) == KERN_SUCCESS)
                cpu = bi.user_time.seconds + bi.user_time.microseconds / 1e6 + bi.system_time.seconds + bi.system_time.microseconds / 1e6; }
        char own[96] = ""; if (t->wkind == 1 && t->waddr) { uint32_t w = 0; vm_size_t g2 = 0;   // 锁等待：锁字 = 持有者句柄 | 0x40000000 | Lock wait: lock word = owner handle | 0x40000000
            if (!vm_read_overwrite(mach_task_self(), t->waddr, 4, (vm_address_t)&w, &g2)) snprintf(own, sizeof own, " 持有者 %#x", w & ~WAITERS_BIT); }
        if (t->wkind == 2 && t->waddr) { uint32_t w = 0, k = 0; vm_size_t g2 = 0;              // 条件等待：关联锁字与条件键的当前值（卡死现场缺这一项） | Condition wait: current values of the associated lock word and the condition key (the deadlock dump lacked this item)
            vm_read_overwrite(mach_task_self(), t->waddr, 4, (vm_address_t)&w, &g2); vm_read_overwrite(mach_task_self(), t->wkey, 4, (vm_address_t)&k, &g2);
            snprintf(own, sizeof own, " 锁字 %#x 条件键 %#llx=%#x", w, t->wkey, k); }
        uint8_t raw[64]; vm_size_t g3 = 0;                                                   // 所等对象（读写锁 / 条件变量所在结构）原始 64 字节：看计数与持有者 | Raw 64 bytes of the object being waited on (the structure holding the read-write lock / condition variable): to see the counts and the owner
        int have_raw = (t->wkind == 1 || t->wkind == 2 || t->wkind == 3) && t->waddr && !vm_read_overwrite(mach_task_self(), t->waddr & ~0xfull, 64, (vm_address_t)raw, &g3) && g3 == 64;
        char life[96]; uint64_t nowns = now_ns();
        if (t->exited) snprintf(life, sizeof life, " 建于拍 %u、退于拍 %u（%.1f 秒前）", t->born_tick, t->exit_tick, (nowns - t->exit_ns) / 1e9); else if (!t->born_ns) snprintf(life, sizeof life, " 进程启动时就在"); else snprintf(life, sizeof life, " 建于拍 %u（%.1f 秒前）", t->born_tick, (nowns - t->born_ns) / 1e9);
        fprintf(stderr, "[dm] 线程 %#x 「%s」优先级 %d 核 %d 掩码 %#llx CPU %.2fs svc %llu %s%s%s 等:%s addr=%#llx%s 最近 svc %#x lr=%s+%#llx\n", t->handle, nm, t->prio, t->core, (unsigned long long)t->mask,
                cpu, t->nsvc, t->exited ? "已退出" : "", t->started ? "" : "未启动", life, kinds[t->wkind & 7], t->waddr, own, t->last_svc,
                m ? m->name : "?", m ? t->last_lr - (uint64_t)m->base : t->last_lr);
#ifdef DM_GAME_ETERNAL
        if (t->nw_kind) {   // [ETERNAL] DM_NATIVE_OS: sleeping on a host futex for an nn::os object (hle_nativeos.c)
            static const char *const nk[] = {"?", "mutex", "condition variable", "semaphore", "event", "rw lock (read)", "rw lock (write)", "stream completion"};
            module_t *lm = module_of((void *)t->nw_lr);
            fprintf(stderr, "[dm]   %#x native wait: %s %#llx for %.1f ms, called from %s+%#llx\n", t->handle, nk[t->nw_kind < 8 ? t->nw_kind : 0],
                    (unsigned long long)t->nw_obj, (now_ns() - t->nw_ns) / 1e6, lm ? lm->name : "?", (unsigned long long)(lm ? t->nw_lr - (uint64_t)lm->base : t->nw_lr));
        }
        if (!t->exited && (g_csched > 0 || t->vcore >= 0))   // [ETERNAL] its emulated core
            fprintf(stderr, "[dm]   %#x core: owns %d (last %d)%s%s%s%s%s\n", t->handle, t->vcore, t->vlast, t->core_wait ? " waiting for a core" : "",
                    t->preempt ? " preempt asked" : "",
#ifdef DM_CS2
                    atomic_load(&t->nocore) ? " no core (taken in host code)" : "", atomic_load(&t->pk) ? " parked in the preemption handler" : "", atomic_load(&t->hdepth) ? " in an SVC" : ""
#else
                    "", "", ""
#endif
                    );
#endif
        if (have_raw) { char hx[200]; int q = 0; for (int i = 0; i < 64; i += 4) q += snprintf(hx + q, sizeof hx - q, "%08x ", *(uint32_t *)(raw + i));
                        fprintf(stderr, "[dm]   %#x 所等对象 %#llx 起 64 字节: %s\n", t->handle, t->waddr & ~0xfull, hx); }
        thr_bt(t);
    }
    // 宿主自建线程（预取、Granny 后台、图形出图、音频等）：不在客体线程表里，按 mach 线程枚举，dladdr 符号化前 12 帧
    // Threads created by the host itself (prefetch, Granny background, graphics present, audio, etc.): not in the guest thread table, enumerated as mach threads, the first 12 frames symbolized with dladdr
    { int gt = atomic_load(&g_G_tid);   // [ETERNAL] the HLE scheduler lock's holder (0 = free)
      if (gt) fprintf(stderr, "[dm] G (HLE scheduler lock) held by tid %#x since hle_thread.c:%d, %.1f ms\n", gt, atomic_load(&g_G_line), (now_ns() - atomic_load(&g_G_since)) / 1e6);
      else fprintf(stderr, "[dm] G (HLE scheduler lock) free\n"); }
    thread_act_array_t ths; mach_msg_type_number_t nth = 0;
    if (task_threads(mach_task_self(), &ths, &nth) == KERN_SUCCESS) {
        for (mach_msg_type_number_t i = 0; i < nth; i++) {
            int guest = 0; for (thr_t *t = g_all; t; t = t->all) if (t->mport == ths[i]) { guest = 1; break; }
            if (!guest && ths[i] != mach_thread_self() && thread_suspend(ths[i]) == KERN_SUCCESS) {
                arm_thread_state64_t st; mach_msg_type_number_t n = ARM_THREAD_STATE64_COUNT;
                if (thread_get_state(ths[i], ARM_THREAD_STATE64, (thread_state_t)&st, &n) == KERN_SUCCESS) {
                    char line[1200]; int p = snprintf(line, sizeof line, "[dm] 宿主线程 %#x:", ths[i]);
                    uint64_t fp = __darwin_arm_thread_state64_get_fp(st), pc = __darwin_arm_thread_state64_get_pc(st);
                    for (int k = 0; k < 12 && p < (int)sizeof line - 80; k++) {
                        Dl_info di; module_t *m = module_of((void *)pc);
                        if (m) p += snprintf(line + p, sizeof line - p, " %s+%#llx", m->name, pc - (uint64_t)m->base);
                        else if (dladdr((void *)pc, &di) && di.dli_sname) p += snprintf(line + p, sizeof line - p, " %s+%#lx", di.dli_sname, (unsigned long)(pc - (uint64_t)di.dli_saddr));
                        else if (dladdr((void *)pc, &di) && di.dli_fname) { const char *b = strrchr(di.dli_fname, '/'); p += snprintf(line + p, sizeof line - p, " %s+%#lx", b ? b + 1 : di.dli_fname, (unsigned long)(pc - (uint64_t)di.dli_fbase)); }   // [ETERNAL] stripped libdm.so: offset for llvm-addr2line
                        else p += snprintf(line + p, sizeof line - p, " %#llx", pc);
                        uint64_t fr[2]; vm_size_t g2 = 0;
                        if (!fp || vm_read_overwrite(mach_task_self(), fp, 16, (vm_address_t)fr, &g2) || g2 != 16 || fr[0] <= fp) break;
                        fp = fr[0]; pc = fr[1] & 0x0000ffffffffffffull;   // [ETERNAL] strip the pointer-authentication bits of saved return addresses
                    }
                    fprintf(stderr, "%s\n", line);
                }
                thread_resume(ths[i]);
            }
            mach_port_deallocate(mach_task_self(), ths[i]);
        }
        vm_deallocate(mach_task_self(), (vm_address_t)ths, nth * sizeof *ths);
    }
}

#ifdef DM_GAME_ETERNAL
// ---------- [Р1 2.12] the hang watch's report (hle_hangwatch.c) ----------
// A live process, not a crash: nothing here may stop the game for long or deadlock it. G is taken only to copy fields (trylock for
// up to 300 ms: a G that stays held is itself the finding, the copy is then racy and says so); file output, guest-memory and /proc
// reads come after it is released. A sampled thread is parked (compat thread_suspend = a signal whose handler waits) only for a
// register copy and process_vm_readv reads of its frame chain: no stdio, malloc, dladdr or lock while it is parked (it may hold any).
enum { HR_MAX = 160, HR_FR = 20, HR_WH = 8 };
typedef struct {
    uint32_t handle, wtag, nhops; int prio, core, vcore, started, exited, host_owned, wkind, native, nw_kind, last_svc, whn;
    uint64_t id, arg, mask, waddr, wkey, wsince, nw_obj, nw_lr, nw_ns, last_lr, nsvc; int64_t wto;
    uint32_t whs[HR_WH]; int wh_type[HR_WH], wh_sig[HR_WH];
    mach_port_t mport; char comm[16];
    __typeof__(((thr_t *)0)->hops[0]) hops[16];
} hr_row;
typedef struct { char st; char wchan[40]; long sys; uint64_t sysarg; unsigned long ticks; } hr_proc;
static void hr_copy(hr_row *rows, int *n, uint64_t *want, int *nw, int *locked) {   // *locked = G was taken (else a racy copy)
    int got = 0;
    for (int i = 0; i < 300 && !got; i++) { if (!pthread_mutex_trylock(&G)) got = 1; else usleep(1000); }
    if (got) G_took(__LINE__);
    *locked = got; int k = 0, w = 0;
    for (thr_t *t = g_all; t && k < HR_MAX; t = t->all) {
        hr_row *r = &rows[k++]; memset(r, 0, sizeof *r);
        r->handle = t->handle; r->id = t->id; r->arg = t->arg; r->prio = t->prio; r->core = t->core; r->mask = t->mask; r->vcore = t->vcore;
        r->started = t->started; r->exited = t->exited; r->host_owned = t->host_owned; r->wkind = t->wkind; r->native = t->native_wait;
        r->nw_kind = t->nw_kind; r->last_svc = t->last_svc; r->last_lr = t->last_lr; r->nsvc = t->nsvc; r->mport = t->mport;
        memcpy(r->comm, t->comm, sizeof r->comm); r->comm[15] = 0;
        if (r->wkind) {
            r->waddr = t->waddr; r->wkey = t->wkey; r->wtag = t->wtag; r->wsince = t->wsince_ns; r->wto = t->wto_ns;
            if (r->wkind == 4 && t->whs) {
                r->whn = t->whn;
                for (int i = 0; i < t->whn && i < HR_WH; i++) {
                    const uint32_t h = t->whs[i]; const unsigned x = h - 0x1000; r->whs[i] = h;
                    if (got && h != H_CUR_THREAD && x > 0 && x < MAX_H) {
                        r->wh_type[i] = g_h[x].type;
                        r->wh_sig[i] = g_h[x].type == O_THREAD ? ((thr_t *)g_h[x].obj)->exited : g_h[x].type == O_EVENT_R ? ((event_t *)g_h[x].obj)->signaled : 0;
                    }
                }
            }
            if (want && w < 62) { if (r->wkind == 2) want[w++] = r->wkey; if (r->wkind == 1 || r->wkind == 2) want[w++] = r->waddr; }
        }
        if (r->nw_kind) { r->nw_obj = t->nw_obj; r->nw_lr = t->nw_lr; r->nw_ns = t->nw_ns; }
        r->nhops = t->nhops; memcpy(r->hops, t->hops, sizeof r->hops);
    }
    if (got) G_UNLOCK();
    *n = k; if (nw) *nw = w;
}
static void hr_procread(mach_port_t tid, hr_proc *p) {
    memset(p, 0, sizeof *p); p->st = '?'; p->sys = -2;
#if defined(__linux__)
    char path[80], buf[1024]; FILE *f;
    snprintf(path, sizeof path, "/proc/self/task/%u/stat", (unsigned)tid);
    if ((f = fopen(path, "r"))) {
        size_t n = fread(buf, 1, sizeof buf - 1, f); fclose(f); buf[n] = 0; char *q = strrchr(buf, ')'); unsigned long ut = 0, st = 0;
        if (q && sscanf(q + 2, "%c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &p->st, &ut, &st) == 3) p->ticks = ut + st;
    }
    snprintf(path, sizeof path, "/proc/self/task/%u/wchan", (unsigned)tid);
    if ((f = fopen(path, "r"))) { size_t n = fread(p->wchan, 1, sizeof p->wchan - 1, f); fclose(f); p->wchan[n] = 0; }
    snprintf(path, sizeof path, "/proc/self/task/%u/syscall", (unsigned)tid);
    if ((f = fopen(path, "r"))) {
        if (fgets(buf, sizeof buf, f)) {
            if (!strncmp(buf, "running", 7)) p->sys = -1;
            else { unsigned long long a0 = 0; if (sscanf(buf, "%ld %llx", &p->sys, &a0) >= 1) p->sysarg = a0; }
        }
        fclose(f);
    }
#else
    (void)tid;
#endif
}
static void hr_sym(uint64_t a, char *b, size_t n) {   // never while a thread is parked (dladdr takes the linker's lock)
    a &= 0x0000FFFFFFFFFFFFull;   // pointer-authentication bits
    module_t *m = module_of((void *)(uintptr_t)a); Dl_info di;
    if (m) snprintf(b, n, "%s+%#llx", m->name, (unsigned long long)(a - (uint64_t)(uintptr_t)m->base));
    else if (a && dladdr((void *)(uintptr_t)a, &di) && di.dli_sname) snprintf(b, n, "%s+%#lx", di.dli_sname, (unsigned long)(a - (uint64_t)(uintptr_t)di.dli_saddr));
    else if (a && dladdr((void *)(uintptr_t)a, &di) && di.dli_fname) { const char *s = strrchr(di.dli_fname, '/'); snprintf(b, n, "%s+%#lx", s ? s + 1 : di.dli_fname, (unsigned long)(a - (uint64_t)(uintptr_t)di.dli_fbase)); }
    else snprintf(b, n, "%#llx", (unsigned long long)a);
}
static const hr_row *hr_find(const hr_row *rows, int n, uint32_t h) { for (int i = 0; i < n; i++) if (rows[i].handle == h) return &rows[i]; return NULL; }
static int hr_rd32(uint64_t a, uint32_t *v) { vm_size_t g = 0; return a > 0x10000 && !vm_read_overwrite(mach_task_self(), a, 4, (vm_address_t)v, &g) && g == 4; }
static void hr_owner(FILE *f, const hr_row *rows, int n, uint32_t word) {
    const uint32_t h = word & ~WAITERS_BIT; const hr_row *o = hr_find(rows, n, h); char nb[48];
    if (o) fprintf(f, " owner %#x \"%s\" guest \"%s\" (%s)", h, o->comm, thr_name_at(o->arg, o->handle, nb, sizeof nb), o->exited ? "EXITED" : o->wkind || o->nw_kind ? "itself waiting" : "not waiting");
    else if (h) fprintf(f, " owner %#x (not a guest thread)", h);
    else fprintf(f, " owner none (word %#x)", word);
}
void dm_nativeos_thread_ops(FILE *f, uint32_t tid, int n) __attribute__((weak));   // hle_nativeos.c (DM_NATIVE_OS)
static const char *const hr_wk[] = {"none", "lock (ArbitrateLock)", "condition (WaitProcessWideKeyAtomic)", "address (WaitForAddress)", "sync objects (WaitSynchronization)"};
static const char *const hr_nk[] = {"?", "mutex", "condition variable", "semaphore", "event", "rw lock (read)", "rw lock (write)", "stream completion"};
// The report body: what every guest thread does and waits on, `rounds` register samples `gap_ms` apart (who runs, where), the progress
// over the sampling window (CPU, SVCs, sync ops), then the sync history of the blocked addresses, the DM_NATIVE_OS objects and the job
// trace (their printers write stderr: fd 2 points at f meanwhile). anchor_tid: the kernel thread that printed the newest anchor
// (marked). summary: a one-line digest for logcat.
void dm_thread_hang_report(FILE *f, int rounds, int gap_ms, int anchor_tid, char *summary, size_t sumn) {
    if (rounds < 1) rounds = 1;
    if (rounds > 10) rounds = 10;
    if (gap_ms < 10) gap_ms = 10;
    if (summary && sumn) summary[0] = 0;
    hr_row *a = calloc(HR_MAX, sizeof *a), *b = calloc(HR_MAX, sizeof *b); hr_proc *pa = calloc(HR_MAX, sizeof *pa), *pb = calloc(HR_MAX, sizeof *pb);
    uint64_t (*smp)[HR_FR + 2] = calloc((size_t)rounds * HR_MAX, sizeof *smp); int *bad = calloc(HR_MAX, sizeof *bad);
    if (!a || !b || !pa || !pb || !smp || !bad) { fprintf(f, "hang report: out of memory\n"); free(a); free(b); free(pa); free(pb); free(smp); free(bad); return; }
    uint64_t want[64]; int na = 0, nb = 0, nw = 0, la = 0, lb = 0;
    const int gt = atomic_load(&g_G_tid), gl = atomic_load(&g_G_line); const uint64_t gs = atomic_load(&g_G_since);
    hr_copy(a, &na, want, &nw, &la);
    const uint64_t t0 = now_ns();
    for (int i = 0; i < na; i++) if (!a[i].exited && a[i].mport) hr_procread(a[i].mport, &pa[i]);
    if (!la) fprintf(f, "G (the HLE scheduler lock): NOT FREED within 300 ms, held by tid %d since hle_thread.c:%d for %.1f ms: the rows below are a racy copy\n", gt, gl, gs && t0 > gs ? (t0 - gs) / 1e6 : -1.0);
    else if (gt) fprintf(f, "G (the HLE scheduler lock): busy (tid %d, hle_thread.c:%d) but taken within 300 ms\n", gt, gl);
    else fprintf(f, "G (the HLE scheduler lock): free\n");
    fprintf(f, "\n== guest threads (%d): wait = the HLE wait (G) or a DM_NATIVE_OS futex wait; proc = /proc state, wchan, syscall nr + arg0 (-1 running) ==\n", na);
    for (int i = 0; i < na; i++) {
        const hr_row *r = &a[i]; const hr_proc *p = &pa[i]; char nb_[48], s1[96];
        hr_sym(r->last_lr, s1, sizeof s1);
        fprintf(f, "thread %#x \"%s\" guest \"%s\" prio %d core %d mask %#llx vcore %d%s%s%s%s | proc %c %s sys %ld %#llx | cpu %.2f s, svc %llu, last svc %#x lr %s\n",
                r->handle, r->comm, thr_name_at(r->arg, r->handle, nb_, sizeof nb_), r->prio, r->core, (unsigned long long)r->mask, r->vcore,
                r->exited ? " EXITED" : "", r->started || r->handle == 0x1001 ? "" : " not started", r->host_owned ? " host-made" : "",
                anchor_tid && (int)r->mport == anchor_tid ? " [printed the newest anchor]" : "",
                p->st, p->wchan[0] ? p->wchan : "-", p->sys, (unsigned long long)p->sysarg, p->ticks / 100.0, (unsigned long long)r->nsvc, r->last_svc, s1);
        if (r->wkind) {
            const double since = r->wsince && t0 > r->wsince ? (t0 - r->wsince) / 1e6 : -1;
            fprintf(f, "  wait: %s addr %#llx", hr_wk[r->wkind & 7], (unsigned long long)r->waddr);
            if (r->wkind == 1) { uint32_t w = 0; fprintf(f, " tag %#x", r->wtag); if (hr_rd32(r->waddr, &w)) hr_owner(f, a, na, w); }
            if (r->wkind == 2) {
                uint32_t w = 0, k = 0; fprintf(f, " key %#llx", (unsigned long long)r->wkey);
                if (hr_rd32(r->wkey, &k)) fprintf(f, "=%#x", k);
                if (hr_rd32(r->waddr, &w)) { fprintf(f, " lock word %#x", w); if (w) hr_owner(f, a, na, w); }
            }
            if (r->wkind == 3) { uint32_t w = 0; if (hr_rd32(r->waddr, &w)) fprintf(f, " value %#x", w); }
            if (r->wkind == 4) {
                fprintf(f, " %d handle(s):", r->whn);
                for (int k = 0; k < r->whn && k < HR_WH; k++) {
                    const hr_row *o = r->wh_type[k] == O_THREAD ? hr_find(a, na, r->whs[k]) : NULL;
                    fprintf(f, " %#x(%s%s%s)", r->whs[k], r->wh_type[k] == O_THREAD ? "thread" : r->wh_type[k] == O_EVENT_R ? "event" : r->wh_type[k] ? "other" : "?",
                            r->wh_sig[k] ? ", signaled" : "", o ? o->exited ? ", exited" : ", alive" : "");
                }
            }
            if (since >= 0) fprintf(f, "; since %.1f ms", since);
            if (r->wto < 0) fprintf(f, ", no timeout\n"); else fprintf(f, ", timeout %.1f ms\n", r->wto / 1e6);
        }
        if (r->nw_kind) {
            char s2[96]; hr_sym(r->nw_lr, s2, sizeof s2);
            fprintf(f, "  wait: native %s %#llx since %.1f ms, called from %s", hr_nk[r->nw_kind < 8 ? r->nw_kind : 0], (unsigned long long)r->nw_obj,
                    r->nw_ns && t0 > r->nw_ns ? (t0 - r->nw_ns) / 1e6 : -1.0, s2);
            if (r->nw_kind == 1) { uint32_t w = 0; if (hr_rd32(r->nw_obj + 0x18, &w)) { fprintf(f, "; critical section word %#x", w); hr_owner(f, a, na, w); } }   // MutexType +0x18
            uint32_t raw[4]; int ok = 1;
            for (int k = 0; k < 4 && ok; k++) ok = hr_rd32(r->nw_obj + 4 * (uint64_t)k, &raw[k]);
            if (ok) fprintf(f, "; object %08x %08x %08x %08x", raw[0], raw[1], raw[2], raw[3]);
            fputc('\n', f);
        } else if (r->native) fprintf(f, "  wait: native host wait (dm_host_lock / a blocking HLE wait), depth %d\n", r->native);
        if (r->nhops) {
            fprintf(f, "  own sync ops (G ring, newest first; L/l lock enter/exit, U unlock, W/w cv wait enter/exit, S signal, K wake):");
            for (uint32_t k = 0; k < 16 && k < r->nhops; k++) {
                const __typeof__(r->hops[0]) *h = &r->hops[(r->nhops - 1 - k) & 15];
                fprintf(f, " [-%.1f ms %c a=%#llx v=%#x r=%d]", t0 > h->ns ? (t0 - h->ns) / 1e6 : 0.0, h->op, (unsigned long long)h->a, h->v, h->r);
            }
            fputc('\n', f);
        }
        if (dm_nativeos_thread_ops) dm_nativeos_thread_ops(f, r->handle, 8);
    }
    fflush(f);
    // ---- register samples (each thread parked only for the copy) ----
    const mach_port_t self = mach_thread_self();
    for (int k = 0; k < rounds; k++) {
        if (k) usleep((useconds_t)gap_ms * 1000);
        for (int i = 0; i < na; i++) {
            uint64_t *s = smp[(size_t)k * HR_MAX + i];
            if (a[i].exited || !a[i].mport || bad[i] || a[i].mport == self) continue;
            if (thread_suspend(a[i].mport) != KERN_SUCCESS) { bad[i] = 1; continue; }
            arm_thread_state64_t st; mach_msg_type_number_t cnt = ARM_THREAD_STATE64_COUNT;
            if (thread_get_state(a[i].mport, ARM_THREAD_STATE64, (thread_state_t)&st, &cnt) == KERN_SUCCESS) {
                uint64_t fp = __darwin_arm_thread_state64_get_fp(st);
                s[0] = __darwin_arm_thread_state64_get_pc(st); s[1] = __darwin_arm_thread_state64_get_lr(st);
                for (int nf = 0; nf < HR_FR && fp && !(fp & 7); nf++) {
                    uint64_t fr[2]; vm_size_t g2 = 0;
                    if (vm_read_overwrite(mach_task_self(), fp, 16, (vm_address_t)fr, &g2) || g2 != 16) break;
                    s[2 + nf] = fr[1];
                    if (fr[0] <= fp) break;
                    fp = fr[0];
                }
                if (!s[0]) s[0] = 1;   // sampled
            }
            thread_resume(a[i].mport);
        }
    }
    fprintf(f, "\n== register samples: %d round(s) %d ms apart (pc, lr | the x29 frame chain; '=' = the same as the round before) ==\n", rounds, gap_ms);
    for (int i = 0; i < na; i++) {
        if (a[i].exited || !a[i].mport) continue;
        if (bad[i]) { fprintf(f, "thread %#x \"%s\": not sampled (no answer to the park signal in 200 ms)\n", a[i].handle, a[i].comm); continue; }
        for (int k = 0; k < rounds; k++) {
            const uint64_t *s = smp[(size_t)k * HR_MAX + i];
            if (!s[0]) continue;
            if (k && !memcmp(s, smp[(size_t)(k - 1) * HR_MAX + i], sizeof *smp)) { fprintf(f, "thread %#x #%d: =\n", a[i].handle, k); continue; }
            char ln[2600], sb[96]; int p = snprintf(ln, sizeof ln, "thread %#x #%d:", a[i].handle, k);
            hr_sym(s[0], sb, sizeof sb); p += snprintf(ln + p, sizeof ln - p, " pc %s", sb);
            hr_sym(s[1], sb, sizeof sb); p += snprintf(ln + p, sizeof ln - p, " lr %s |", sb);
            for (int q = 2; q < HR_FR + 2 && s[q] && p < (int)sizeof ln - 100; q++) { hr_sym(s[q], sb, sizeof sb); p += snprintf(ln + p, sizeof ln - p, " %s", sb); }
            fprintf(f, "%s\n", ln);
        }
    }
    // ---- progress over the window ----
    hr_copy(b, &nb, NULL, NULL, &lb);
    for (int i = 0; i < nb; i++) if (!b[i].exited && b[i].mport) hr_procread(b[i].mport, &pb[i]);
    const double win = (now_ns() - t0) / 1e9;
    fprintf(f, "\n== progress over %.2f s (CPU from /proc, SVCs, own G sync ops; 'same wait' = still in the wait it was in)%s ==\n", win, lb ? "" : " (racy copy: G held)");
    int sp = 0, run = 0, blk = 0, live = 0;
    for (int i = 0; i < nb; i++) {
        const hr_row *r = &b[i], *o = hr_find(a, na, r->handle);
        if (!o || r->exited) continue;
        live++;
        const int j = (int)(o - a); const double cpu = pb[i].ticks >= pa[j].ticks ? (pb[i].ticks - pa[j].ticks) / 100.0 : 0;
        const int same = (r->wkind && r->wkind == o->wkind && r->waddr == o->waddr && r->wsince == o->wsince) ||
                         (r->nw_kind && r->nw_kind == o->nw_kind && r->nw_obj == o->nw_obj && r->nw_ns == o->nw_ns);
        fprintf(f, "thread %#x \"%s\": cpu %.0f %%, svc +%llu, sync ops +%u%s\n", r->handle, r->comm, win > 0 ? cpu / win * 100 : 0, (unsigned long long)(r->nsvc - o->nsvc),
                r->nhops - o->nhops, same ? ", same wait" : r->wkind || r->nw_kind ? ", in another wait at the end" : ", not in a wait at the end");
        if (cpu > 0.005 || r->nsvc != o->nsvc) {
            run++;
            if (summary && sp < (int)sumn - 48) sp += snprintf(summary + sp, sumn - sp, "%s%#x %.0f%%", run > 1 ? ", " : "progress in: ", r->handle, win > 0 ? cpu / win * 100 : 0);
        } else if (same) blk++;
    }
    if (summary && sp < (int)sumn - 80) snprintf(summary + sp, sumn - sp, "%sin the same wait the whole window: %d of %d live; G %s", run ? "; " : "no guest thread progressed; ", blk, live, la ? "free" : "HELD");
    // ---- the sync history of the blocked addresses: copied under G (the ring is written under it), printed after ----
    fprintf(f, "\n== sync history of the blocked addresses (G ring, copied under G) ==\n");
    {
        enum { PER = 24, LAST = 40 };
        sync_ev_t *ev = calloc((size_t)nw * PER + LAST, sizeof *ev); int *cnt = calloc((size_t)nw + 1, sizeof *cnt);
        int got = 0; uint64_t n = 0, t_end = 0;
        for (int i = 0; i < 300 && !got; i++) { if (!pthread_mutex_trylock(&G)) got = 1; else usleep(1000); }
        if (got) G_took(__LINE__);
        if (got && ev && cnt && g_sync_n) {
            n = g_sync_n; const uint64_t lo = n > SYNC_RING ? n - SYNC_RING : 0; t_end = g_sync[(n - 1) & (SYNC_RING - 1)].ns;
            for (int i = 0; i < nw; i++) {
                int dup = !want[i]; for (int j = 0; j < i; j++) dup |= want[j] == want[i];
                if (dup) { cnt[i] = -1; continue; }
                for (uint64_t k = n; k > lo && cnt[i] < PER; k--) { const sync_ev_t *e = &g_sync[(k - 1) & (SYNC_RING - 1)]; if (e->a == want[i] || e->b == want[i]) ev[(size_t)i * PER + cnt[i]++] = *e; }
            }
            for (uint64_t k = n; k > lo && cnt[nw] < LAST; k--) ev[(size_t)nw * PER + cnt[nw]++] = g_sync[(k - 1) & (SYNC_RING - 1)];
        }
        if (got) G_UNLOCK();
        if (!got) fprintf(f, "(G was not freed within 300 ms: not read)\n");
        if (ev && cnt && n) {
            fprintf(f, "%llu ops so far (ring %d); per blocked address the newest %d (L/l lock enter/exit, U unlock, W/w cv wait enter/exit, S signal (r = woken | left<<16), K wake (v = woken thread)); ms before the newest op\n",
                    (unsigned long long)n, SYNC_RING, PER);
            for (int i = 0; i <= nw; i++) {
                if (cnt[i] < 0) continue;
                if (i < nw) fprintf(f, "sync @%#llx:\n", (unsigned long long)want[i]); else fprintf(f, "the newest %d ops:\n", cnt[i]);
                for (int k = 0; k < cnt[i]; k++) {
                    const sync_ev_t *e = &ev[(size_t)i * PER + k];
                    fprintf(f, "  -%.3f ms %#x %c a=%#llx b=%#llx v=%#x r=%d\n", (t_end - e->ns) / 1e6, e->tid, e->op, (unsigned long long)e->a, (unsigned long long)e->b, e->v, e->r);
                }
            }
        }
        free(ev); free(cnt);
    }
    // ---- the older printers (stderr) into f ----
    fflush(f); fflush(stderr);
    const int sv = dup(2);
    if (sv >= 0 && dup2(fileno(f), 2) >= 0) {
        uint64_t jw[64][2]; int nj = 0; uint64_t no[64]; uint32_t nt[64]; int nn = 0;
        for (int i = 0; i < na && nj < 64; i++) if (a[i].wkind == 2) { jw[nj][0] = a[i].wkey - 0x20; jw[nj][1] = a[i].handle; nj++; }
        for (int i = 0; i < na && nj < 64; i++) if (a[i].nw_kind == 3) { jw[nj][0] = a[i].nw_obj; jw[nj][1] = a[i].handle; nj++; }
        for (int i = 0; i < na && nn < 64; i++) if (a[i].nw_kind > 0 && a[i].nw_kind < 7 && !a[i].exited) { no[nn] = a[i].nw_obj; nt[nn] = a[i].handle; nn++; }
        fprintf(stderr, "\n== job trace (nn::os semaphore calls of the job system; empty without DM_JOBTRACE) ==\n");
        dm_jobtrace_dump(jw, nj);
        void dm_nativeos_dump(const uint64_t *, const uint32_t *, int) __attribute__((weak));
        if (dm_nativeos_dump) { fprintf(stderr, "\n== DM_NATIVE_OS: the objects native waiters sleep on, the op ring ==\n"); dm_nativeos_dump(no, nt, nn); }
        fflush(stderr); dup2(sv, 2);
    }
    if (sv >= 0) close(sv);
    free(a); free(b); free(pa); free(pb); free(smp); free(bad);
}
#endif

// ---------- [DOOM] yields, sleeps and spin waits (nxnative hle_thread.c) ----------
// Yield back-off: a run of yields with no other SVC between them (and no progress, thr_yield) is plain sched_yield for its first
// 2 ms; after that each yield sleeps an eighth of the run so far, between 10 and 250 us, so a poll-and-yield loop (frame limiters,
// idle job workers) stops being a host busy spin. DM_YIELD_BACKOFF=0 turns it off; DM_YIELD_BACKOFF=<cap us>[:<start us>]
static uint64_t yield_backoff_ns(uint64_t run_ns) {
    static int64_t cap = -1, start = 2000000;
    if (cap < 0) { const char *e = getenv("DM_YIELD_BACKOFF"); int64_t c = 250000;
        if (e && *e) { c = atoll(e) * 1000; const char *q = strchr(e, ':'); if (q) start = atoll(q + 1) * 1000; }
        cap = c;
        if (!cap) LOG("DM_YIELD_BACKOFF=0: no back-off on repeated yields"); }
    if (!cap || run_ns < (uint64_t)start) return 0;
    uint64_t s = run_ns / 8; if (s < 10000) s = 10000;
    return s < (uint64_t)cap ? s : (uint64_t)cap;
}
static void yield_for(thr_t *me, uint64_t run_ns) {
    uint64_t bo = yield_backoff_ns(run_ns);
    if (bo) { me->nbackoff++; me->sleeping = 1; struct timespec ts = {0, (long)bo}; nanosleep(&ts, 0); me->sleeping = 0; }
    else sched_yield();
}
// One yield SVC (me may be NULL). A yield whose caller's callee-saved x19-x28 differ from both of the last two yields is progress
// (a loop that yields once per item of work): it returns at once with no host call, as a yield with nothing else to run does on
// the Switch. Polls keep their registers and go on to the back-off
static void thr_yield(thr_t *me, const uint64_t *regs) {
    if (!me) { sched_yield(); return; }
    uint64_t y0 = now_ns(), sig = 0xcbf29ce484222325ull;
    for (int i = 19; i <= 28; i++) sig = (sig ^ regs[i]) * 0x100000001b3ull;
    int moved = me->yrun_svc + 1 == me->nsvc && me->yrun_sig != sig && me->yrun_sig2 != sig;
    me->nyield++; if (me->yrun_svc + 1 != me->nsvc || moved) me->yrun_t0 = y0; me->yrun_svc = me->nsvc; me->yrun_sig2 = me->yrun_sig; me->yrun_sig = sig;
    if (!moved) yield_for(me, y0 - me->yrun_t0);
    if (me->handle == 0x1001) { g_main_yield_ns += now_ns() - y0; g_main_yield_n++; }
}
// Spin waits (the rewriter's spin gate, when patch_nso.py emits one): a guest loop polling memory with no SVC. Polls on for its
// first DM_SPIN_POLL us (2000), then sleeps as a run of yields does. DM_SPIN=0: never sleeps. gate = the gate address, site = loop head
#define SPIN_GAP_NS 20000
void dm_spin_wait(uint64_t gate, uint64_t site) {
    (void)gate; (void)site;
    static int on = -1; static uint64_t poll_ns;
    if (on < 0) { const char *e = getenv("DM_SPIN"), *p = getenv("DM_SPIN_POLL"); poll_ns = (p && *p ? strtoull(p, 0, 10) : 2000) * 1000; on = !(e && *e && atoi(e) == 0); }
    thr_t *me = pthread_getspecific(g_keythr);
    if (!me) return;
    uint64_t now = now_ns();
    if (me->srun_svc != me->nsvc || now - me->spin_ret > SPIN_GAP_NS) me->srun_t0 = now;   // a new wait
    me->srun_svc = me->nsvc; me->nspin++;
    if (on && now - me->srun_t0 >= poll_ns) { me->nyield++;
#ifdef DM_CS2
        // preemptive cores: a guest loop that has polled for poll_ns waits for another thread; its back-off sleep leaves the core to
        // any waiter there (on Horizon it would spin on; here the thread it waits for may be the waiter)
        int rel = 0;
        if (g_csched == 2 && !me->host_owned) { G_LOCK(); if (me->vcore >= 0 && cs2_has_waiter(me, 1)) { core_release(me); rel = 1; g_cs.spins_rel++; } G_UNLOCK(); }
        yield_for(me, now - me->srun_t0);
        if (rel) { G_LOCK(); core_request(me); G_UNLOCK(); }
#else
        yield_for(me, now - me->srun_t0);
#endif
    }
    me->spin_ret = now_ns();
}
// Sleep until dl (host monotonic ns) on time: each step sleeps 3/4 of the remaining time until within 20 us (timer slack overshoot;
// bionic's default slack is 50 us, more under power saving)
static void sleep_precise(uint64_t dl) {
    for (int i = 0; i < 16; i++) {
        uint64_t now = now_ns(); if (now + 20000 >= dl) return;
        uint64_t rem = dl - now, s = rem < 100000 ? rem : rem - rem / 4;
        struct timespec ts = {(time_t)(s / 1000000000u), (long)(s % 1000000000u)}; nanosleep(&ts, 0);
    }
}
// A guest thread sleeps ns the way SleepThread does: on the guest clock under the deterministic clock, else on time
void dm_guest_sleep_ns(int64_t ns) {
    if (ns <= 0) return;
    if (dm_detclock_enabled()) {
        uint64_t deadline = guest_ns() + (uint64_t)ns;
        while (guest_ns() < deadline) { struct timespec ts = {0, 1000000}; nanosleep(&ts, 0); }
        return;
    }
    thr_t *me = pthread_getspecific(g_keythr); if (me) me->sleeping = 1;
    sleep_precise(now_ns() + (uint64_t)ns);
    if (me) me->sleeping = 0;
}
static _Atomic uint64_t g_preempt_n, g_preempt_ns;   // same-core handoffs: count and total wait
void dm_handoff_stats(uint64_t *n, uint64_t *ns) { *n = g_preempt_n; *ns = g_preempt_ns; }
static int svc_thread_impl(int num, uint64_t *regs);
int svc_thread(int num, uint64_t *regs) {
    const int yield = num == 0x0B && (int64_t)regs[0] <= 0;   // SleepThread 0 / -1 / -2 (read before the SVC writes its result)
    int r = svc_thread_impl(num, regs);
#ifdef DM_GAME_ETERNAL
    {   thr_t *me = pthread_getspecific(g_keythr);   // core scheduler: give the core up when a better thread asked for it, or after a yield
        if (me && csched_on() == 1 && !me->host_owned && (me->preempt || (yield && me->vcore >= 0))) {   // mode 2: dm_csched_svc_leave, SleepThread
            G_LOCK(); if (me->preempt || yield) { core_release(me); core_request(me); } G_UNLOCK(); }
    }
#endif
#ifdef DM_GAME_DOOM
    thr_t *me = pthread_getspecific(g_keythr);
    static int handoff = -1;   // DM_HANDOFF=0 turns the same-core wake handoff off (diagnosis of a suspected handoff stall)
    if (handoff < 0) { const char *e = getenv("DM_HANDOFF"); handoff = !(e && *e && atoi(e) == 0); if (!handoff) LOG("DM_HANDOFF=0: no same-core wake handoffs"); }
#ifdef DM_GAME_ETERNAL
    if (g_csched == 2 && me) me->yield_pending = 0;   // preemptive cores: the woken thread preempts its core's holder itself
#endif
    if (me && me->yield_pending && handoff) {   // this SVC woke / started a higher-priority thread pinned to our core: let it run until it blocks
        uint64_t t0 = now_ns(); int w = dm_yield_to_core_peers(0);
        if (w) { g_preempt_n++; g_preempt_ns += now_ns() - t0; }
    }
    if (me) { me->yield_pending = 0; me->hand_epoch++; }   // the handoff is complete
#endif
    return r;
}
static int svc_thread_impl(int num, uint64_t *regs) {
    { thr_t *me = pthread_getspecific(g_keythr); if (me) { me->last_svc = num; me->last_lr = regs[30]; if (!(++me->nsvc & 4095) && !me->host_owned) thr_self_name(me, 0); } }   // [0.5] renamed while running
    if (g_flag.thr && num != 0x0B) { thr_t *me = pthread_getspecific(g_keythr); LOG("[%#x] svc %#x x0=%#llx x1=%#llx x2=%#llx x3=%#llx", me ? me->handle : 0, num, regs[0], regs[1], regs[2], regs[3]); }
    switch (num) {
    case 0x08: {  // CreateThread(→w1 句柄; x1 入口, x2 参数, x3 栈顶, w4 优先级, w5 核) | CreateThread(→w1 handle; x1 entry, x2 argument, x3 stack top, w4 priority, w5 core)
        thr_t *t = calloc(1, sizeof *t);
        pthread_cond_init(&t->cv, NULL); t->vcore = t->vlast = -1;
        t->entry = regs[1]; t->arg = regs[2]; t->stack_top = regs[3] & ~0xFull;
#ifdef DM_GAME_DOOM
        // Ideal core -2 (use the process value) = the process default core 0 with an affinity of just that core, as in the kernel;
        // a negative core used to reach GetCurrentProcessorNumber
        t->prio = (int)regs[4]; t->core = (int)regs[5] >= 0 ? (int)regs[5] : 0; t->mask = 1ull << t->core;
#else
        t->prio = (int)regs[4]; t->core = (int)regs[5]; t->mask = t->core >= 0 ? 1ull << t->core : 7;
#endif
        t->born_ns = now_ns(); t->born_tick = dm_thread_tick_fn ? dm_thread_tick_fn() : 0;
        G_LOCK(); t->handle = h_new(O_THREAD, t); t->id = g_next_id++; t->all = g_all; g_all = t; G_UNLOCK();
        pthread_attr_t a; pthread_attr_init(&a);
#ifdef DM_GAME_ETERNAL
        if (direct_threads()) {   // [1.1 27.11] the guest's stack + 1 MiB for our driver, a 16 KiB guard (as the old big stack's)
            const uint64_t g = dm_svc_stack_size ? dm_svc_stack_size(t->stack_top) : 0;
            t->own_stack = g ? g : ~0ull;
            pthread_attr_setstacksize(&a, etr_vkn_direct_stack_size(g)); pthread_attr_setguardsize(&a, 16384);
        } else
#endif
        pthread_attr_setstacksize(&a, 1 << 20);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);   // 退出即回收宿主资源（客体经句柄等待，不 join） | Host resources are reclaimed on exit (the guest waits through the handle, no join)
        if (pthread_create(&t->pt, &a, thread_main, t)) die("pthread_create");
        pthread_attr_destroy(&a);
        if (g_flag.thr) LOG("CreateThread h=%#x entry=%#llx arg=%#llx sp=%#llx prio=%d core=%d", t->handle, t->entry, t->arg, t->stack_top, t->prio, t->core);
        regs[0] = 0; regs[1] = t->handle; return 1;
    }
    case 0x09: {  // StartThread(w0)
        G_LOCK();
        thr_t *t = h_get((uint32_t)regs[0], O_THREAD);
        if (t) { t->started = 1; pthread_cond_signal(&t->cv); note_runnable(t); }
        G_UNLOCK();
        regs[0] = t ? 0 : R_BAD_HANDLE; return 1;
    }
    case 0x0A: thread_exit(cur()); return 1;
    case 0x0B: {  // SleepThread(x0 ns)；0/-1/-2 = 各类让出 | SleepThread(x0 ns); 0/-1/-2 = the various kinds of yield
        int64_t ns = (int64_t)regs[0];
#ifdef DM_GAME_DOOM
        {   // a sleep, and YieldToAnyThread (-2), take the thread off its core: its part in a handoff ends
            thr_t *me = pthread_getspecific(g_keythr);
            uint64_t t0 = g_flag.bootprof ? now_ns() : 0;
#ifdef DM_GAME_ETERNAL
            const uint64_t tw0 = tlw_on() ? tlw_now() : 0;   // [Р7] a sleep / a yield of the frame timeline
#endif
            if ((ns > 0 || ns == -2) && me && me->nhand) { G_LOCK(); hand_leave(me); G_UNLOCK(); }
#ifdef DM_CS2
            // preemptive cores: a sleep leaves its core; a yield hands it to a waiter of the same or a better priority there (-2 =
            // YieldToAnyThread: any waiter) and asks for a core again afterwards
            int cs_rel = 0;
            if (me && g_csched == 2 && !me->host_owned) { G_LOCK();
                if (me->vcore >= 0 && (ns > 0 || cs2_has_waiter(me, ns == -2))) { core_release(me); cs_rel = 1; if (ns > 0) g_cs.sleeps_rel++; else g_cs.yields_rel++; }
                G_UNLOCK(); }
#endif
            if ((ns > 0 && dm_detclock_enabled()) || ns >= 20000) dm_guest_sleep_ns(ns);
            else thr_yield(me, regs);   // yields, and sleeps under 20 us (sleep_precise would return at once): back-off path
#ifdef DM_CS2
            if (cs_rel) { G_LOCK(); core_request(me); G_UNLOCK(); }
#endif
            if (g_flag.bootprof) { uint64_t d = now_ns() - t0; dm_prof_add(PROF_SLEEP, d, 0); if (me && me->handle == 0x1001) dm_prof_add(PROF_MAIN_WAIT, d, 0); }
#ifdef DM_GAME_ETERNAL
            if (tw0) etr_tl_guest_wait(TLW_SLEEP, ns > 0 ? 1 : 0, tlw_site(regs[30]), tw0, tlw_now());   // [Р7] (sub 1 = a sleep, 0 = a yield)
#endif
            return 1;
        }
#endif
        uint64_t t0 = g_flag.bootprof ? now_ns() : 0;
        if (ns > 0 && dm_detclock_enabled()) {
            uint64_t deadline = guest_ns() + (uint64_t)ns;
            while (guest_ns() < deadline) { struct timespec ts = {0, 1000000}; nanosleep(&ts, 0); }
        } else if (ns > 0) { struct timespec ts = {ns / 1000000000, ns % 1000000000}; nanosleep(&ts, 0); }
        else {   // 让出（0 / -1 / -2）。主线程的让出次数与耗时记账：游戏渲染任务图「等全部做完」是纯轮询 + 让出（main+0x15ee898），量它占一帧多少 | Yield (0 / -1 / -2). Count and time of the main thread's yields are recorded: the game's render task graph "wait for everything to finish" is pure polling + yield (main+0x15ee898); measure how much of a frame it takes
            thr_t *me = pthread_getspecific(g_keythr);
            if (me && me->handle == 0x1001) { uint64_t y0 = now_ns(); sched_yield(); g_main_yield_ns += now_ns() - y0; g_main_yield_n++; }
            else sched_yield();
        }
        if (g_flag.bootprof) { uint64_t d = now_ns() - t0; dm_prof_add(PROF_SLEEP, d, 0); thr_t *me = pthread_getspecific(g_keythr); if (me && me->handle == 0x1001) dm_prof_add(PROF_MAIN_WAIT, d, 0); }
        return 1;
    }
    case 0x0C: { thr_t *t = h_get((uint32_t)regs[1], O_THREAD); regs[0] = t ? 0 : R_BAD_HANDLE; regs[1] = t ? (uint64_t)t->prio : 0; return 1; }
    case 0x0D: { thr_t *t = h_get((uint32_t)regs[0], O_THREAD); if (t) t->prio = (int)regs[1]; regs[0] = t ? 0 : R_BAD_HANDLE; return 1; }
    case 0x0E: { thr_t *t = h_get((uint32_t)regs[2], O_THREAD);
                 regs[0] = t ? 0 : R_BAD_HANDLE; regs[1] = t ? (uint64_t)(uint32_t)t->core : 0; regs[2] = t ? t->mask : 0; return 1; }
    case 0x0F: {  // SetThreadCoreMask(w0, w1 理想核, x2 掩码)：-1 = 用进程缺省、-2/-3 = 不改理想核；宿主只记账 | SetThreadCoreMask(w0, w1 ideal core, x2 mask): -1 = use the process default, -2/-3 = leave the ideal core unchanged; the host only keeps the bookkeeping
        thr_t *t = h_get((uint32_t)regs[0], O_THREAD);
#ifdef DM_GAME_DOOM
        // -2 = process default (ideal core 0, mask of just that core), -1 = don't care, -3 = keep the ideal core; an ideal core outside
        // the new mask moves to the lowest core of the mask, as in Horizon (per-core job queues read GetCurrentProcessorNumber)
        if (t) { int c = (int)regs[1]; if (c >= 0) t->core = c; if (c == -2) { t->core = 0; t->mask = 1; } else if (regs[2]) t->mask = regs[2];
            if (t->mask && (t->core < 0 || !(t->mask >> t->core & 1))) t->core = __builtin_ctzll(t->mask);
#ifdef DM_GAME_ETERNAL
            if (t->vcore >= 0 && !(t->mask >> t->vcore & 1)) { G_LOCK();   // migrated off a core the new mask excludes
                if (t->vcore >= 0) { if (!csched_on()) { vcore_leave(t); vcore_enter(t); } else if (t == cur()) { core_release(t); core_request(t); }
#ifdef DM_CS2
                    else if (g_csched == 2) { if (!t->preempt) { t->preempt = 1; t->preempt_by = 0; t->sig_gap = 1; atomic_store(&t->sig_defer, 0); cs2_signal(t); } }   // preempted at once
#endif
                    else t->preempt = 1; }
                G_UNLOCK(); }
#endif
        }
#else
        if (t) { int c = (int)regs[1]; if (c >= 0) t->core = c; else if (c == -1) t->core = 0; if (regs[2]) t->mask = regs[2]; }
#endif
        regs[0] = t ? 0 : R_BAD_HANDLE; return 1;
    }
#ifdef DM_GAME_DOOM
    case 0x10: { thr_t *t = cur(); int c = t->core;   // never negative: no ideal core reports the lowest core the mask allows
#ifdef DM_GAME_ETERNAL
                 { int vc = t->vcore; if (vc >= 0) { regs[0] = (uint64_t)(uint32_t)vc; return 1; } }   // emulated migration (vcore_enter) / the owned core
#ifdef DM_CS2
                 if (g_csched == 2 && t->vlast >= 0) { regs[0] = (uint64_t)(uint32_t)t->vlast; return 1; }   // core taken while in host code: the last one
#endif
#endif
                 regs[0] = (uint64_t)(uint32_t)(c >= 0 ? c : t->mask ? __builtin_ctzll(t->mask) : 0); return 1; }
#else
    case 0x10: regs[0] = (uint64_t)(uint32_t)cur()->core; return 1;
#endif
    case 0x25: { thr_t *t = h_get((uint32_t)regs[1], O_THREAD); regs[0] = t ? 0 : R_BAD_HANDLE; regs[1] = t ? t->id : 0; return 1; }

    case 0x1A: {  // ArbitrateLock(w0 持有者句柄, x1 地址, w2 本线程标签) | ArbitrateLock(w0 owner handle, x1 address, w2 this thread's tag)
        thr_t *t = cur(); uint64_t addr = regs[1];
        G_LOCK();
        int64_t r = 0;
        sync_log('L', addr, regs[0], ld32(addr), 0);
        if (ld32(addr) == ((uint32_t)regs[0] | WAITERS_BIT)) { t->waddr = addr; t->wtag = (uint32_t)regs[2]; r = block(t, 1, -1); sync_log('l', addr, regs[0], ld32(addr), (int32_t)r); }
        G_UNLOCK();
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x1B: G_LOCK(); sync_log('U', regs[0], 0, ld32(regs[0]), 0); lock_handoff(regs[0]); G_UNLOCK(); regs[0] = 0; return 1;
    case 0x1C: {  // WaitProcessWideKeyAtomic(x0 锁地址, x1 条件键, w2 标签, x3 超时) | WaitProcessWideKeyAtomic(x0 lock address, x1 condition key, w2 tag, x3 timeout)
        thr_t *t = cur(); uint64_t addr = regs[0], key = regs[1];
        G_LOCK();
        // 顺序要紧：先置条件键 = 1，再放互斥锁。SDK 的 InternalConditionVariable::Signal 在用户态先读条件键、为 0 就不发 svc 0x1D；
        // 用户态抢互斥锁也不经过 G。原先先 lock_handoff 后置键：放锁后、置键前，别的线程可在用户态抢到锁、改完条件、读到键 0 就不唤醒，
        // 本线程随后挂上去永远等不到（并行负载下资源表读写锁 main+0x320e5e0 卡死：读者计数 0、锁空闲、写者条件键 1、写者仍在等）。
        // 挂进等待链在 block 里、仍持 G：svc 0x1D 要取 G，不会落在这之前
        // The order matters: first set the condition key = 1, then release the mutex. The SDK's InternalConditionVariable::Signal first reads the condition key in user mode, and does not issue svc 0x1D if it is 0;
        // grabbing the mutex in user mode does not go through G either. It used to do lock_handoff first and set the key after: after the release and before the key was set, another thread could grab the lock in user mode, change the condition, read key 0 and not wake anyone,
        // and this thread would then link itself in and wait forever (under parallel load the resource table read-write lock main+0x320e5e0 deadlocked: reader count 0, lock free, writer condition key 1, writer still waiting).
        // Linking into the wait chain happens inside block, still holding G: svc 0x1D has to take G, so it cannot land before this
#ifdef DM_TEST_HOOKS
#define CV_TEST_HOOK() { extern void (*dm_test_cv_after_release)(void); if (dm_test_cv_after_release) dm_test_cv_after_release(); }   // 单测：紧跟放锁之后、挂链之前 | Unit test: right after releasing the lock, before linking into the wait chain
#else
#define CV_TEST_HOOK()
#endif
        sync_log('W', key, addr, ld32(key), (int32_t)(regs[3] > 0x7fffffffull ? -1 : (int64_t)regs[3] / 1000000));
#ifndef DM_TEST_CV_OLD_ORDER
        st32(key, 1);
        t->wkey = key; t->waddr = addr; t->wtag = (uint32_t)regs[2];
        lock_handoff(addr); CV_TEST_HOOK();
#else   // 仅单测 t_condvar 的负对照：还原修复前「先放锁、后置键」的顺序 | Negative control for the unit test t_condvar only: restores the pre-fix order "release the lock first, set the key after"
        lock_handoff(addr); CV_TEST_HOOK();
        st32(key, 1);
        t->wkey = key; t->waddr = addr; t->wtag = (uint32_t)regs[2];
#endif
        int64_t r = block(t, 2, (int64_t)regs[3]);   // 超时：不重新拿锁（用户态自己拿） | Timeout: the lock is not re-acquired (user mode takes it itself)
        sync_log('w', key, addr, ld32(addr), (int32_t)r);
        G_UNLOCK();
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x1D: {  // SignalProcessWideKey(x0 条件键, w1 个数，<=0 全部) | SignalProcessWideKey(x0 condition key, w1 count, <=0 all)
        uint64_t key = regs[0]; int cnt = (int)regs[1], n = 0;
        G_LOCK();
        for (thr_t *w; (cnt <= 0 || n < cnt) && (w = pick(2, key)); n++) lock_acquire_for(w, w->waddr, w->wtag);   // 按内核顺序；转为锁等待或被唤醒后不再是 kind 2 | In kernel order; once turned into a lock wait or woken it is no longer kind 2
        int left = 0; for (thr_t *w = g_wait; w; w = w->next) if (w->wkind == 2 && w->wkey == key) { left = 1; break; }
        sync_log('S', key, (uint64_t)(uint32_t)cnt, ld32(key), n | (left << 16));
        if (!left) st32(key, 0);
        G_UNLOCK();
        regs[0] = 0; return 1;
    }

    case 0x34: {  // WaitForAddress(x0 地址, w1 类型, w2 值, x3 超时)：0 小于则等、1 小于则减一再等、2 相等则等 | WaitForAddress(x0 address, w1 type, w2 value, x3 timeout): 0 wait if less than, 1 decrement if less than then wait, 2 wait if equal
        thr_t *t = cur(); uint64_t addr = regs[0]; int type = (int)regs[1]; int32_t val = (int32_t)regs[2];
        G_LOCK();
        int64_t r; uint32_t v = ld32(addr);
#ifdef DM_GAME_DOOM
        int ok = type == 3 ? __atomic_load_n((uint64_t *)addr, __ATOMIC_SEQ_CST) == regs[2] : type == 2 ? (int32_t)v == val : (int32_t)v < val;   // type 3: 64-bit wait if equal (Horizon 18)
#else
        int ok = type == 2 ? (int32_t)v == val : (int32_t)v < val;
#endif
        if (ok && type == 1) { while (!cas32(addr, &v, v - 1)) if (!((int32_t)v < val)) { ok = 0; break; } }
        if (!ok) r = R_BAD_STATE;
        else { t->waddr = addr; r = block(t, 3, (int64_t)regs[3]); }
        G_UNLOCK();
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x35: {  // SignalToAddress(x0 地址, w1 类型, w2 值, w3 个数)：0 唤醒、1 相等则加一并唤醒、2 相等则按等待数改值并唤醒 | SignalToAddress(x0 address, w1 type, w2 value, w3 count): 0 wake, 1 increment if equal and wake, 2 if equal modify the value by waiter count and wake
        uint64_t addr = regs[0]; int type = (int)regs[1]; int32_t val = (int32_t)regs[2]; int cnt = (int)regs[3];
        G_LOCK();
        int nw = 0; for (thr_t *w = g_wait; w; w = w->next) if (w->wkind == 3 && w->waddr == addr) nw++;
        int64_t r = 0;
        if (type != 0) {
            int32_t nv = val + 1;
            if (type == 2) {
                // [ETERNAL] waking all with waiters sets value - 1: Atmosphère's KAddressArbiter had value - 2 and fixed it in commit
                // 5f2d713 ("kern: mea culpa"); yuzu / nxnative copied the old -2 (the DOOM path took it from nxnative)
#ifdef DM_GAME_ETERNAL
                if (cnt <= 0) nv = nw > 0 ? val - 1 : val + 1;
#else
                if (cnt <= 0) nv = nw > 0 ? val - 2 : val + 1;   // DOOM 2016 / D2R keep what they were tested with
#endif
                else nv = nw == 0 ? val + 1 : nw <= cnt ? val - 1 : val;
            }
            uint32_t e = (uint32_t)val;
            if (!cas32(addr, &e, (uint32_t)nv)) r = R_BAD_STATE;
        }
        if (!r) { int n = 0;
            for (thr_t *w; (cnt <= 0 || n < cnt) && (w = pick(3, addr)); n++) wake(w, 0); }
        G_UNLOCK();
        regs[0] = (uint64_t)r; return 1;
    }

    case 0x45: {  // CreateEvent(→w1 写端, w2 读端) | CreateEvent(→w1 write end, w2 read end)
        event_t *e = calloc(1, sizeof *e); e->refs = 2;
        G_LOCK(); uint32_t hw = h_new(O_EVENT_W, e), hr = h_new(O_EVENT_R, e); G_UNLOCK();
        regs[0] = 0; regs[1] = hw; regs[2] = hr; return 1;
    }
    case 0x11: case 0x12: case 0x17: {  // SignalEvent(写端) / ClearEvent(任一端) / ResetSignal(读端，未触发报错) | SignalEvent(write end) / ClearEvent(either end) / ResetSignal(read end, error if not signaled)
        G_LOCK();
        // SignalEvent 只认写端；ClearEvent 两端都认；ResetSignal 只认读端
        // SignalEvent accepts only the write end; ClearEvent accepts both ends; ResetSignal accepts only the read end
        uint32_t h = (uint32_t)regs[0];
        event_t *e = num == 0x11 ? h_peek(h, O_EVENT_W) : num == 0x17 ? h_peek(h, O_EVENT_R)
                   : (h_peek(h, O_EVENT_W) ? h_peek(h, O_EVENT_W) : h_peek(h, O_EVENT_R));
        int64_t r = 0;
        if (!e) { r = (num == 0x17 && h_peek(h, O_THREAD)) ? R_BAD_STATE : R_BAD_HANDLE;
                  if (r == R_BAD_HANDLE) LOG("事件 SVC %#x 句柄无效 %#x", num, h); }
        else if (num == 0x11) { e->signaled = 1; WAKE_SYNC(e); }
        else if (num == 0x17 && !e->signaled) r = R_BAD_STATE;
        else e->signaled = 0;
        G_UNLOCK();
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x18: {  // WaitSynchronization(→w1 下标; x1 句柄数组, w2 个数, x3 超时) | WaitSynchronization(→w1 index; x1 handle array, w2 count, x3 timeout)
        thr_t *t = cur(); const uint32_t *hs = (const uint32_t *)regs[1]; int n = (int)regs[2]; int64_t ns = (int64_t)regs[3];
        int64_t deadline = ns > 0 ? (dm_detclock_enabled() ? (int64_t)guest_ns() : now_mono_ns()) + ns : 0;
        G_LOCK();
        int64_t r; int idx = -1;
        for (;;) {
            if (t->cancel) { t->cancel = 0; r = R_CANCELLED; break; }
            int bad = 0;
            for (int i = 0; i < n && idx < 0; i++) if (sig_obj(hs[i], &bad)) idx = i;
            if (bad) { r = R_BAD_HANDLE; break; }
            if (idx >= 0) { r = 0; break; }
            int64_t left = ns < 0 ? -1 : ns == 0 ? 0 : deadline - (dm_detclock_enabled() ? (int64_t)guest_ns() : now_mono_ns());
            if (ns > 0 && left <= 0) { r = R_TIMEOUT; break; }
            t->whs = hs; t->whn = n; int64_t br = block(t, 4, left); t->whs = NULL; t->whn = 0;
            if (br == R_TIMEOUT) { r = R_TIMEOUT; break; }
        }
        G_UNLOCK();
        regs[0] = (uint64_t)r; regs[1] = idx >= 0 ? (uint64_t)idx : 0; return 1;
    }
    case 0x19: {  // CancelSynchronization(w0 线程) | CancelSynchronization(w0 thread)
        G_LOCK();
        thr_t *t = h_get((uint32_t)regs[0], O_THREAD);
        if (t) { t->cancel = 1; if (t->wkind == 4) wake(t, -1); }
        G_UNLOCK();
        regs[0] = t ? 0 : R_BAD_HANDLE; return 1;
    }
    case 0x16: {  // CloseHandle(w0)：事件两端都关才释放；线程句柄关闭后槽位回收，对象在线程也退出后释放 | CloseHandle(w0): an event is freed only when both ends are closed; after a thread handle is closed the slot is recycled, and the object is freed once the thread has also exited
        G_LOCK();
        unsigned i = (uint32_t)regs[0] - 0x1000;
        if (i > 0 && i < MAX_H && (g_h[i].type == O_EVENT_R || g_h[i].type == O_EVENT_W)) {
#ifdef DM_GAME_DOOM
            if (g_h[i].type == O_EVENT_W) se_unbind((uint32_t)regs[0]);   // a service SystemEvent binding lives as long as its write handle
#endif
            event_t *e = g_h[i].obj; if (--e->refs == 0) free(e);
            g_h[i].type = O_FREE; g_h[i].obj = NULL;
        } else if (i > 0 && i < MAX_H && g_h[i].type == O_THREAD) {
            thr_t *t = g_h[i].obj;
            g_h[i].type = O_FREE; g_h[i].obj = NULL;
            t->closed = 1;
            if (t->exited) thr_free(t);
        }
        G_UNLOCK();
        regs[0] = 0; return 1;
    }
    }
    return 0;
}

// ---------- 服务层的 SystemEvent ----------
// 真机：服务把内核事件的读端交给客户端，客体经 SDK nn::os 等待。宿主：在客体线程上调 SDK 自己的
// CreateSystemEvent(跨进程=true)，SDK 经 SVC 0x45 建出内核事件；记下写端句柄，之后任何线程（含宿主音频线程）都可触发。
// ---------- SystemEvent of the service layer ----------
// Real device: the service hands the read end of a kernel event to the client, and the guest waits on it through SDK nn::os. Host: on a guest thread, call the SDK's own
// CreateSystemEvent(inter-process=true), and the SDK creates the kernel event through SVC 0x45; the write-end handle is recorded, after which any thread (including the host audio thread) can signal it.
// Binding table: guest SystemEventType address -> write-end handle of its kernel event, plus a binding identity that survives neither
// address nor handle reuse. [DOOM] An entry lives as long as its write handle: CloseHandle removes it (se_unbind), so a SystemEvent
// destroyed and created again at the same address gets a new kernel event (nxnative hle_thread.c). Lock order: G, then g_se_lock.
static struct { void *ev; uint32_t wh; uint64_t id; } g_se[512];
static int g_nse;
static uint64_t g_next_se_id = 1;
static pthread_mutex_t g_se_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t se_find(void *ev) {   // caller holds g_se_lock
    for (int i = 0; i < g_nse; i++) if (g_se[i].ev == ev) return g_se[i].wh;
    return 0;
}
static void se_unbind(uint32_t wh) {   // caller holds G
    pthread_mutex_lock(&g_se_lock);
    for (int i = 0; i < g_nse; ) if (g_se[i].wh == wh) g_se[i] = g_se[--g_nse]; else i++;
    pthread_mutex_unlock(&g_se_lock);
}
void hle_bind_system_event(void *ev, int autoclear) {      // 必须在客体线程上调（要执行 SDK 代码） | Must be called on a guest thread (it has to execute SDK code)
    pthread_mutex_lock(&g_se_lock); uint32_t wh = se_find(ev); pthread_mutex_unlock(&g_se_lock);
    if (wh) return;
    if (!pthread_getspecific(g_keythr)) die("hle_bind_system_event 须在客体线程上调用");
    static uint32_t (*create)(void *, int, int); static uint32_t (*getw)(const void *);
    if (!create) { create = guest_sym("_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb");
                   getw = guest_sym("_ZN2nn2os30GetWritableHandleOfSystemEventEPKNS0_15SystemEventTypeE"); }
    uint32_t r = create(ev, autoclear, 1);
    if (r) die("CreateSystemEvent 失败 %#x", r);
    wh = getw(ev);
    pthread_mutex_lock(&g_se_lock);
    if (g_nse >= (int)(sizeof g_se / sizeof g_se[0])) die("SystemEvent 绑定表满");
    g_se[g_nse].ev = ev; g_se[g_nse].wh = wh; g_se[g_nse++].id = g_next_se_id++;
    pthread_mutex_unlock(&g_se_lock);
}
#ifdef DM_GAME_DOOM
// Lookup and signal under one hold of G (CloseHandle unbinds under G too, so the handle cannot be closed and reused in between).
// An unbound event is bound on the spot as manual-clear on a guest thread; off one (audio / vsync helpers signalling an event the
// game destroyed) it is skipped with one red line
void hle_signal_system_event(void *ev) {
    for (int bound = 0; ; bound = 1) {
        G_LOCK();
        pthread_mutex_lock(&g_se_lock); uint32_t wh = se_find(ev); pthread_mutex_unlock(&g_se_lock);
        if (wh) {
            event_t *e = h_get(wh, O_EVENT_W);
            if (!e) die("SystemEvent write-end handle invalid %#x", wh);
            e->signaled = 1; WAKE_SYNC(e);
            G_UNLOCK();
            return;
        }
        G_UNLOCK();
        if (bound) die("SystemEvent %p still not found after binding", ev);
        if (!pthread_getspecific(g_keythr)) { static int once; if (!__atomic_exchange_n(&once, 1, __ATOMIC_RELAXED)) LOG("[RED] SystemEvent %p signalled off a guest thread after the game destroyed it: skipped", ev); return; }
        hle_bind_system_event(ev, 0);   // guest code (SVCs take G): outside the lock
    }
}
#else
void hle_signal_system_event(void *ev) {   // 未绑定的按手动清除即时绑定（只能在客体线程上发生） | An unbound one is bound on the spot as manual-clear (can only happen on a guest thread)
    pthread_mutex_lock(&g_se_lock); uint32_t wh = se_find(ev); pthread_mutex_unlock(&g_se_lock);
    if (!wh) { hle_bind_system_event(ev, 0); pthread_mutex_lock(&g_se_lock); wh = se_find(ev); pthread_mutex_unlock(&g_se_lock); }
    G_LOCK();
    event_t *e = h_get(wh, O_EVENT_W);
    if (!e) die("SystemEvent 写端句柄失效 %#x", wh);
    e->signaled = 1; wake_sync_waiters();
    G_UNLOCK();
}
#endif
// The binding identity of a bound event (0 = not bound): a producer that outlives the binding signals through it, and a replacement
// binding at the same address / handle is never signalled by a stale producer
uint64_t hle_system_event_binding(void *ev) {
    uint64_t id = 0;
    pthread_mutex_lock(&g_se_lock);
    for (int i = 0; i < g_nse; i++) if (g_se[i].ev == ev) { id = g_se[i].id; break; }
    pthread_mutex_unlock(&g_se_lock);
    return id;
}
int hle_signal_system_event_binding(uint64_t binding) {
    G_LOCK();
    uint32_t wh = 0;
    pthread_mutex_lock(&g_se_lock);
    for (int i = 0; i < g_nse; i++) if (g_se[i].id == binding) { wh = g_se[i].wh; break; }
    pthread_mutex_unlock(&g_se_lock);
    event_t *e = wh ? h_peek(wh, O_EVENT_W) : NULL;
    if (e) { e->signaled = 1; WAKE_SYNC(e); }
    G_UNLOCK();
    return e != NULL;
}
// Signal only a bound event, from any thread; 0 when it is not bound (never bound, or destroyed). For state changes the front end
// reports (a controller connected), where binding off a guest thread is impossible
int hle_signal_bound_system_event(void *ev) {
    G_LOCK();
    pthread_mutex_lock(&g_se_lock); uint32_t wh = se_find(ev); pthread_mutex_unlock(&g_se_lock);
    event_t *e = wh ? h_peek(wh, O_EVENT_W) : NULL;
    if (e) { e->signaled = 1; WAKE_SYNC(e); }
    G_UNLOCK();
    return e != NULL;
}
// Clear a bound service SystemEvent (any thread), as the service does when its condition ends (oe notification queue emptied)
void hle_clear_system_event(void *ev) {
    G_LOCK();
    pthread_mutex_lock(&g_se_lock); uint32_t wh = se_find(ev); pthread_mutex_unlock(&g_se_lock);
    event_t *e = wh ? h_peek(wh, O_EVENT_W) : NULL;
    if (e) e->signaled = 0;
    G_UNLOCK();
}
