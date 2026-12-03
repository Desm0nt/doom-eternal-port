// [6.1 3.12] Host test of the DM_NATIVE_OS sleep bookkeeping in dm/host/hle_thread.c with the real hle_nativeos.c and hle_svc_census.c:
// guest threads made by CreateThread / StartThread (mask 0x7, as the game's job workers), each sleeping on a shared job semaphore (the
// herd), on events (ping-pong) and on a contended mutex. Checked: every unit taken and every ping answered (no lost wake-up), the
// emulated core counts back to the main thread's alone after the threads exit (the CAS word of vcore_enter), GetCurrentProcessorNumber
// inside the mask while running, and where the bookkeeping ran: DM_NATIVE_OS_FAST=1 (default) - every futex sleep without G, =0 - every
// one under G; the census lines print. x86-64 Linux (WSL): dm/host/tests/etr_nos_test.sh (plain, ASan + UBSan, TSan; FAST 1 and 0).
#include "../dm.h"
#include <mach/mach.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>

// ---- host stubs (as etr_hangwatch_test.c) ----
struct dm_flags g_flag;
uint64_t g_t0_ns;
module_t g_mod[MAX_MOD]; int g_nmod;
pthread_key_t g_keytlr;   // loader.c: the guest's ThreadLocalRegion (hle_nativeos.c reads the current ThreadType* at +0x1f8)
void crash_thread_init(void) {}
void guest_thread_init(void) {}
void *guest_sym(const char *name) { (void)name; return NULL; }
module_t *module_of(const void *p) { (void)p; return NULL; }
void dm_prof_add(int id, uint64_t ns, uint64_t bytes) { (void)id; (void)ns; (void)bytes; }
uint64_t now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
uint64_t guest_ns(void) { return now_ns(); }
int dm_detclock_enabled(void) { return 0; }
void dm_jobtrace_dump(uint64_t (*want)[2], int nwant) { (void)want; (void)nwant; }
void dm_hostwrite_dump(uint64_t a, uint64_t n, uint64_t tick0) { (void)a; (void)n; (void)tick0; }
void hlecount_census(double frames) { (void)frames; }
pid_t pthread_gettid_np(pthread_t t) { (void)t; return gettid(); }
kern_return_t task_threads(mach_port_t task, thread_act_array_t *out, mach_msg_type_number_t *n) { (void)task; *out = NULL; *n = 0; return KERN_FAILURE; }
kern_return_t thread_info(thread_act_t t, int flavor, thread_info_t out, mach_msg_type_number_t *count) { (void)t; (void)flavor; (void)out; (void)count; return KERN_FAILURE; }
kern_return_t thread_suspend(thread_act_t t) { (void)t; return KERN_FAILURE; }
kern_return_t thread_resume(thread_act_t t) { (void)t; return KERN_FAILURE; }
kern_return_t thread_get_state(thread_act_t t, int flavor, thread_state_t out, mach_msg_type_number_t *count) { (void)t; (void)flavor; (void)out; (void)count; return KERN_FAILURE; }

int svc_thread(int num, uint64_t *regs);
uint32_t svc_thread_main_init(void);
void *dm_nativeos_lookup(const char *name);
int dm_thread_vrun(int c);
void dm_thread_nos_sleeps(uint64_t *fast, uint64_t *under_g);
void dm_svc_census(uint64_t frames);
// the nn::os entry points, as main's GOT gets them
typedef void (*f_v)(void *); typedef int (*f_i)(void *); typedef void (*f_vi)(void *, int); typedef void (*f_vii)(void *, int, int); typedef void (*f_vbi)(void *, int, int);
static f_vii InitializeSemaphore; static f_v AcquireSemaphore; static f_vi ReleaseSemaphore;
static f_vbi InitializeEvent; static f_v SignalEvent, WaitEvent;
static f_vbi InitializeMutex; static f_v LockMutex, UnlockMutex;

static int g_fail, g_pass;
#define CHECK(c, ...) do { if (c) g_pass++; else { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// a guest thread: dm_thread_enter (called by hle_thread.c's thread_main) runs entry(arg) with a fake ThreadLocalRegion, then ExitThread
typedef struct { void (*fn)(int); int idx; uint8_t pad[0x400]; } garg_t;   // (thr_name reads the ThreadType's name pointer at arg+0x1a0: 0)
static _Alignas(64) uint8_t g_tlr[16][0x800];
static void tlr_setup(int i, uint32_t handle) {
    uint8_t *tlr = g_tlr[i]; *(uint8_t **)(tlr + 0x1f8) = tlr + 0x400; *(uint32_t *)(tlr + 0x400 + 0x1b0) = handle;
    pthread_setspecific(g_keytlr, tlr);
}
void dm_call_on_stack(uint64_t sp, void (*fn)(void *), void *arg) { (void)sp; fn(arg); abort(); }   // [relmods] HLE-06 thread-exit-hoststack (entry.S; x86 hosts never record a host sp: fn on this stack)
void pc_note(const char *id, int applied, const char *fmt, ...) { (void)id; (void)applied; (void)fmt; }   // [relmods] hle_pc.c
void dm_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp) {
    (void)entry; (void)sp;
    garg_t *a = (garg_t *)(uintptr_t)arg;
    tlr_setup(a->idx, 0x2000 + (uint32_t)a->idx);
    a->fn(a->idx);
    uint64_t r[32] = {0}; svc_thread(0x0A, r);   // ExitThread: pthread_exit
    abort();
}
enum { W = 6, UNITS = 20000, PINGS = 20000, LOCKS = 20000 };
static _Alignas(64) uint8_t g_jobs[0x40], g_ev[W][0x40], g_back[W][0x40], g_mtx[0x40];
static _Atomic int g_taken, g_stop, g_bad_core, g_done; static long g_shared;
static void worker(int i) {
    uint64_t r[32] = {0};
    for (int k = 0; k < PINGS / W; k++) {
        WaitEvent(g_ev[i]); SignalEvent(g_back[i]);
        if (k % 16 == 0) { memset(r, 0, sizeof r); svc_thread(0x10, r); if (r[0] > 2) atomic_fetch_add(&g_bad_core, 1); }   // GetCurrentProcessorNumber
        LockMutex(g_mtx); g_shared++; UnlockMutex(g_mtx);
    }
    for (int k = 0; k < LOCKS / W; k++) { LockMutex(g_mtx); g_shared++; UnlockMutex(g_mtx); }
    for (;;) { AcquireSemaphore(g_jobs); if (atomic_load(&g_stop)) break; atomic_fetch_add(&g_taken, 1); }
    atomic_fetch_add(&g_done, 1);
}
static void msleep(int ms) { struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000}; nanosleep(&ts, 0); }

int main(void) {
    alarm(240);
    setenv("DM_SVC_CENSUS", "1", 1);
    pthread_key_create(&g_keytlr, NULL);
    svc_thread_main_init(); tlr_setup(15, 0x1001);
    const char *fe = getenv("DM_NATIVE_OS_FAST"); const int fast = !(fe && *fe == '0');
    unsetenv("DM_NATIVE_OS");   // the default: on
    InitializeSemaphore = (f_vii)dm_nativeos_lookup("_ZN2nn2os19InitializeSemaphoreEPNS0_13SemaphoreTypeEii");
    AcquireSemaphore = (f_v)dm_nativeos_lookup("_ZN2nn2os16AcquireSemaphoreEPNS0_13SemaphoreTypeE");
    ReleaseSemaphore = (f_vi)dm_nativeos_lookup("_ZN2nn2os16ReleaseSemaphoreEPNS0_13SemaphoreTypeEi");
    InitializeEvent = (f_vbi)dm_nativeos_lookup("_ZN2nn2os15InitializeEventEPNS0_9EventTypeEbNS0_14EventClearModeE");
    SignalEvent = (f_v)dm_nativeos_lookup("_ZN2nn2os11SignalEventEPNS0_9EventTypeE");
    WaitEvent = (f_v)dm_nativeos_lookup("_ZN2nn2os9WaitEventEPNS0_9EventTypeE");
    InitializeMutex = (f_vbi)dm_nativeos_lookup("_ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi");
    LockMutex = (f_v)dm_nativeos_lookup("_ZN2nn2os9LockMutexEPNS0_9MutexTypeE");
    UnlockMutex = (f_v)dm_nativeos_lookup("_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE");
    CHECK(InitializeSemaphore && AcquireSemaphore && ReleaseSemaphore && SignalEvent && WaitEvent && LockMutex && UnlockMutex, "DM_NATIVE_OS unset: the functions bind (default on)");
    if (g_fail) { printf("etr_nos_test: %d passed, %d failed\n", g_pass, g_fail); return 1; }
    const int vrun0 = dm_thread_vrun(0) + dm_thread_vrun(1) + dm_thread_vrun(2) + dm_thread_vrun(3);
    CHECK(vrun0 == 1, "the main thread alone on the emulated cores at the start (%d)", vrun0);
    InitializeSemaphore(g_jobs, 0, 0x7fffffff); InitializeMutex(g_mtx, 0, 0);
    for (int i = 0; i < W; i++) { InitializeEvent(g_ev[i], 0, 1); InitializeEvent(g_back[i], 0, 1); }
    dm_svc_census(1);   // starts the window
    static garg_t ga[W];
    for (int i = 0; i < W; i++) {
        ga[i].fn = worker; ga[i].idx = i;
        uint64_t r[32] = {0, 0x1000 /* entry: unused */, (uint64_t)(uintptr_t)&ga[i], 0, 45, (uint64_t)(int64_t)-2};   // CreateThread(entry, arg, sp, prio 45, core -2)
        svc_thread(0x08, r); CHECK(r[0] == 0, "CreateThread %d: %#llx", i, (unsigned long long)r[0]);
        uint64_t m[32] = {r[1], (uint64_t)(int64_t)-3, 7}; svc_thread(0x0F, m);   // SetThreadCoreMask(keep the ideal core, mask 0x7): the job workers' mask
        uint64_t s[32] = {r[1]}; svc_thread(0x09, s);
    }
    for (int k = 0; k < PINGS / W; k++) for (int i = 0; i < W; i++) { SignalEvent(g_ev[i]); WaitEvent(g_back[i]); }
    int released = 0;
    for (int k = 0; released < UNITS; k++) {
        const int n = k % 7 == 0 ? 3 : k % 5 == 0 ? 2 : 1; ReleaseSemaphore(g_jobs, n); released += n;
        if (k % 32 == 0) while (atomic_load(&g_taken) + 8 < released) { struct timespec ts = {0, 20000}; nanosleep(&ts, 0); }
    }
    for (int i = 0; i < 5000 && atomic_load(&g_taken) < released; i++) msleep(1);
    CHECK(atomic_load(&g_taken) == released, "taken %d of %d", atomic_load(&g_taken), released);
    atomic_store(&g_stop, 1); ReleaseSemaphore(g_jobs, W);
    for (int i = 0; i < 5000 && atomic_load(&g_done) < W; i++) msleep(1);
    CHECK(atomic_load(&g_done) == W, "workers done %d of %d", atomic_load(&g_done), W);
    msleep(50);   // their ExitThread
    LockMutex(g_mtx); const long sh = g_shared; UnlockMutex(g_mtx);
    CHECK(sh == (long)(PINGS / W + LOCKS / W) * W, "mutex counter %ld", sh);
    CHECK(!atomic_load(&g_bad_core), "GetCurrentProcessorNumber outside the mask %d times", atomic_load(&g_bad_core));
    const int vrun1 = dm_thread_vrun(0) + dm_thread_vrun(1) + dm_thread_vrun(2) + dm_thread_vrun(3);
    CHECK(vrun1 == 1, "emulated cores after the workers exited: %d running (want 1: the main thread) [%d %d %d %d]", vrun1, dm_thread_vrun(0), dm_thread_vrun(1), dm_thread_vrun(2), dm_thread_vrun(3));
    uint64_t sf = 0, sg = 0; dm_thread_nos_sleeps(&sf, &sg);
    if (fast) CHECK(sf > 100 && sg == 0, "DM_NATIVE_OS_FAST=1: futex sleeps without G %llu (want > 100), under G %llu (want 0)", (unsigned long long)sf, (unsigned long long)sg);
    else CHECK(sg > 100 && sf == 0, "DM_NATIVE_OS_FAST=0: futex sleeps under G %llu (want > 100), without G %llu (want 0)", (unsigned long long)sg, (unsigned long long)sf);
    dm_svc_census(100);   // the lines: [dm] gate/10s, nativeos/10s, G/10s
    printf("etr_nos_test (DM_NATIVE_OS_FAST=%d): %d passed, %d failed\n", fast, g_pass, g_fail);
    return g_fail ? 1 : 0;
}
