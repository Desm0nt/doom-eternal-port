// [Р1 2.12] Host test of the hang watch: dm/host/hle_hangwatch.c (the trigger step, the report file, the watch thread) and the report
// body in dm/host/hle_thread.c (dm_thread_hang_report: rows, owner, own sync ops, register samples, progress). x86-64 Linux (WSL): the
// thread park of android/compat/mach_thread.c reads aarch64 registers, so this file parks threads the same way with x86-64 ones.
// Build + run: dm/host/tests/etr_hangwatch_test.sh (plain, ASan + UBSan, TSan).
#include "../dm.h"
#include "../hle_hangwatch.h"
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>

// ---- host stubs (as t_condvar_stub.c) ----
struct dm_flags g_flag;
uint64_t g_t0_ns;
module_t g_mod[MAX_MOD]; int g_nmod;
void crash_thread_init(void) {}
void guest_thread_init(void) {}
void dm_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp) { (void)entry; (void)arg; (void)sp; abort(); }
void dm_call_on_stack(uint64_t sp, void (*fn)(void *), void *arg) { (void)sp; (void)fn; (void)arg; abort(); }   // [relmods] HLE-06 thread-exit-hoststack (entry.S): x86 hosts never record a host sp
void pc_note(const char *id, int applied, const char *fmt, ...) { (void)id; (void)applied; (void)fmt; }   // [relmods] hle_pc.c
void *guest_sym(const char *name) { (void)name; return NULL; }
module_t *module_of(const void *p) { (void)p; return NULL; }
void dm_prof_add(int id, uint64_t ns, uint64_t bytes) { (void)id; (void)ns; (void)bytes; }
uint64_t now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
uint64_t guest_ns(void) { return now_ns(); }
int dm_detclock_enabled(void) { return 0; }
static int g_jobtrace_calls;
void dm_jobtrace_dump(uint64_t (*want)[2], int nwant) { (void)want; (void)nwant; g_jobtrace_calls++; fprintf(stderr, "[dm] job trace: (test stub)\n"); }
pid_t pthread_gettid_np(pthread_t t) { (void)t; return gettid(); }
kern_return_t task_threads(mach_port_t task, thread_act_array_t *out, mach_msg_type_number_t *n) { (void)task; *out = NULL; *n = 0; return KERN_FAILURE; }
kern_return_t thread_info(thread_act_t t, int flavor, thread_info_t out, mach_msg_type_number_t *count) { (void)t; (void)flavor; (void)out; (void)count; return KERN_FAILURE; }
// ---- the park (compat thread_suspend) with x86-64 registers ----
enum { ST_IDLE, ST_REQ, ST_HELD, ST_RESUME };
static _Atomic int s_state, s_target; static arm_thread_state64_t s_regs; static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int s_parks;
static void on_park(int sig, siginfo_t *si, void *uc_) {
    (void)sig; (void)si; int want = ST_REQ;
    if (atomic_load(&s_target) != gettid() || !atomic_compare_exchange_strong(&s_state, &want, ST_IDLE)) return;
    const ucontext_t *uc = uc_; memset(&s_regs, 0, sizeof s_regs);
#if defined(__x86_64__)
    s_regs.__pc = (uint64_t)uc->uc_mcontext.gregs[REG_RIP]; s_regs.__fp = (uint64_t)uc->uc_mcontext.gregs[REG_RBP]; s_regs.__sp = (uint64_t)uc->uc_mcontext.gregs[REG_RSP];
    s_regs.__lr = s_regs.__sp ? *(const uint64_t *)(uintptr_t)s_regs.__sp : 0;   // whatever is on top: a hint only
#else
    (void)uc;
#endif
    atomic_fetch_add(&s_parks, 1);
    atomic_store(&s_state, ST_HELD);
    while (atomic_load(&s_state) != ST_RESUME) { struct timespec ts = {0, 100000}; nanosleep(&ts, NULL); }
    atomic_store(&s_state, ST_IDLE);
}
static pthread_once_t s_once = PTHREAD_ONCE_INIT;
static void park_install(void) { struct sigaction sa = {.sa_sigaction = on_park, .sa_flags = SA_SIGINFO | SA_RESTART}; sigemptyset(&sa.sa_mask); sigaction(SIGRTMIN + 4, &sa, NULL); }
kern_return_t thread_suspend(thread_act_t t) {
    if ((pid_t)t == gettid()) return KERN_FAILURE;
    pthread_once(&s_once, park_install);
    pthread_mutex_lock(&s_lock);
    atomic_store(&s_target, (int)t); atomic_store(&s_state, ST_REQ);
    if (!syscall(SYS_tgkill, getpid(), (pid_t)t, SIGRTMIN + 4))
        for (int i = 0; i < 2000; i++) { if (atomic_load(&s_state) == ST_HELD) return KERN_SUCCESS; struct timespec ts = {0, 100000}; nanosleep(&ts, NULL); }
    int want = ST_REQ;
    if (!atomic_compare_exchange_strong(&s_state, &want, ST_IDLE)) { while (atomic_load(&s_state) != ST_HELD) {} return KERN_SUCCESS; }
    atomic_store(&s_target, 0); pthread_mutex_unlock(&s_lock); return KERN_FAILURE;
}
kern_return_t thread_get_state(thread_act_t t, int flavor, thread_state_t out, mach_msg_type_number_t *count) {
    if (flavor != ARM_THREAD_STATE64 || atomic_load(&s_state) != ST_HELD || atomic_load(&s_target) != (int)t) return KERN_FAILURE;
    memcpy(out, &s_regs, sizeof s_regs); if (count) *count = ARM_THREAD_STATE64_COUNT; return KERN_SUCCESS;
}
kern_return_t thread_resume(thread_act_t t) {
    if (atomic_load(&s_state) != ST_HELD || atomic_load(&s_target) != (int)t) return KERN_FAILURE;
    atomic_store(&s_state, ST_RESUME); while (atomic_load(&s_state) != ST_IDLE) {}
    atomic_store(&s_target, 0); pthread_mutex_unlock(&s_lock); return KERN_SUCCESS;
}
// ---- the watch's sources (weak in hle_hangwatch.c) ----
static _Atomic uint32_t a_n[3]; static _Atomic uint64_t a_t[3];   // launch, load, map: count and the newest's time
long long dm_anchor_get(int kind, int n) { if (kind < 0 || kind > 2) return -1; if (n <= 0) return atomic_load(&a_n[kind]); return n == (int)atomic_load(&a_n[kind]) ? (long long)atomic_load(&a_t[kind]) : -1; }
int dm_anchor_tid(int kind) { (void)kind; return 4242; }
static _Atomic uint64_t h_edges, h_edge_ns, h_reads; static _Atomic uint64_t c_presents, c_frames;
void dm_hid_edges(uint64_t *edges, uint64_t *edge_ns, uint64_t *edge_btn, uint64_t *cur_btn, uint64_t *reads) {
    *edges = atomic_load(&h_edges); *edge_ns = atomic_load(&h_edge_ns); *edge_btn = 1; *cur_btn = 0; *reads = atomic_load(&h_reads);
}
int etr_vkn_tick_counts(uint64_t *presents, uint64_t *game_frames) { *presents = atomic_load(&c_presents); *game_frames = atomic_load(&c_frames); return 1; }

int svc_thread(int num, uint64_t *regs);
uint32_t svc_thread_main_init(void);

static int g_fail, g_pass;
#define CHECK(c, ...) do { if (c) g_pass++; else { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---- 1. the trigger step ----
#define S(x) ((uint64_t)((x) * 1e9))
typedef struct { hw_state st; hw_obs o; int fired[4], first_at_ms[4]; } sim_t;
static void sim_init(sim_t *m, int max_auto) { memset(m, 0, sizeof *m); dm_hangwatch_init_state(&m->st, 10.0, max_auto); for (int i = 0; i < 4; i++) m->first_at_ms[i] = -1; }
// advance to t (s) in 250 ms looks; presents / frames per look as given
static void sim_run(sim_t *m, double t_end, int presents_per_look, int frames_per_look) {
    while (m->o.now < S(t_end)) {
        m->o.now += S(0.25); m->o.presents += (uint64_t)presents_per_look; m->o.frames += (uint64_t)frames_per_look; m->o.have_frames = 1;
        char why[400]; const int k = dm_hangwatch_step(&m->st, &m->o, why, sizeof why);
        if (k) { m->fired[k]++; if (m->first_at_ms[k] < 0) m->first_at_ms[k] = (int)(m->o.now / 1000000); }
        m->o.request = 0;
    }
}
static void press(sim_t *m) { m->o.edges++; m->o.edge_ns = m->o.now; }
static void anchor(sim_t *m, int kind) { if (kind == 0) m->o.n_launch++; if (kind == 1) m->o.n_load++; if (kind == 2) { m->o.n_map++; m->o.t_map = m->o.now; } }
static void test_step(void) {
    sim_t m;
    // a) the good load: launch #2, map #2, A at +3 s, LevelLoadCompleted 40 ms later -> nothing
    sim_init(&m, 3); m.o.now = S(100); anchor(&m, 0); anchor(&m, 2); anchor(&m, 1);   // the shell: launch/map/load #1
    sim_run(&m, 120, 30, 0); anchor(&m, 0); sim_run(&m, 128, 30, 0); anchor(&m, 2);
    sim_run(&m, 131, 30, 0); press(&m); sim_run(&m, 131.25, 30, 0); anchor(&m, 1); sim_run(&m, 200, 30, 30);
    CHECK(!m.fired[HW_LOADSCREEN] && !m.fired[HW_FREEZE], "good load: fired %d / %d", m.fired[HW_LOADSCREEN], m.fired[HW_FREEZE]);
    // b) R1: the same, no LevelLoadCompleted -> one load-screen report 10 s after the press (within one look), never again
    sim_init(&m, 3); m.o.now = S(100); anchor(&m, 0); anchor(&m, 2); anchor(&m, 1);
    sim_run(&m, 120, 30, 0); anchor(&m, 0); sim_run(&m, 128, 30, 0); anchor(&m, 2);
    sim_run(&m, 131, 30, 0); press(&m); sim_run(&m, 300, 30, 0);
    CHECK(m.fired[HW_LOADSCREEN] == 1 && m.first_at_ms[HW_LOADSCREEN] >= 141000 && m.first_at_ms[HW_LOADSCREEN] <= 141250, "R1: fired %d at %d ms (want 1 at 141000..141250)", m.fired[HW_LOADSCREEN], m.first_at_ms[HW_LOADSCREEN]);
    CHECK(!m.fired[HW_FREEZE], "R1: no freeze report (%d)", m.fired[HW_FREEZE]);
    // c) a press before the map (in the menu), none after: the player has not pressed on the load screen yet -> nothing
    sim_init(&m, 3); m.o.now = S(100); anchor(&m, 0); anchor(&m, 2); anchor(&m, 1);
    sim_run(&m, 120, 30, 0); press(&m); anchor(&m, 0); sim_run(&m, 128, 30, 0); anchor(&m, 2); sim_run(&m, 400, 30, 0);
    CHECK(!m.fired[HW_LOADSCREEN], "press before the map: fired %d", m.fired[HW_LOADSCREEN]);
    // d) R1 but the screen stopped too (no presents): the stall watch's case, not this one
    sim_init(&m, 3); m.o.now = S(100); anchor(&m, 0); anchor(&m, 2); anchor(&m, 1);
    sim_run(&m, 128, 30, 0); anchor(&m, 0); anchor(&m, 2); sim_run(&m, 131, 30, 0); press(&m); sim_run(&m, 131.5, 30, 0); sim_run(&m, 200, 0, 0);
    CHECK(!m.fired[HW_LOADSCREEN], "no presents: fired %d", m.fired[HW_LOADSCREEN]);
    // e) in a level: frames stop at 200 s, presents go on, a press at 202 s -> one freeze report at 210 s
    sim_init(&m, 3); m.o.now = S(100); anchor(&m, 0); anchor(&m, 2); anchor(&m, 1);
    sim_run(&m, 200, 30, 30); sim_run(&m, 202, 30, 0); press(&m); sim_run(&m, 400, 30, 0);
    CHECK(m.fired[HW_FREEZE] == 1 && m.first_at_ms[HW_FREEZE] >= 210000 && m.first_at_ms[HW_FREEZE] <= 210250, "freeze: fired %d at %d ms (want 1 at 210000..210250)", m.fired[HW_FREEZE], m.first_at_ms[HW_FREEZE]);
    // f) the same stop without a press (a player idle in the game's pause menu) -> nothing
    sim_init(&m, 3); m.o.now = S(100); anchor(&m, 0); anchor(&m, 2); anchor(&m, 1); sim_run(&m, 200, 30, 30); sim_run(&m, 400, 30, 0);
    CHECK(!m.fired[HW_FREEZE], "freeze without a press: fired %d", m.fired[HW_FREEZE]);
    // g) a level load in progress (launch > load): frames stop, presses -> nothing
    sim_init(&m, 3); m.o.now = S(100); anchor(&m, 0); anchor(&m, 2); anchor(&m, 1); sim_run(&m, 200, 30, 30);
    anchor(&m, 0); sim_run(&m, 203, 30, 0); press(&m); sim_run(&m, 260, 30, 0);
    CHECK(!m.fired[HW_FREEZE] && !m.fired[HW_LOADSCREEN], "loading: fired %d / %d", m.fired[HW_FREEZE], m.fired[HW_LOADSCREEN]);
    // h) back in the menu after a level (frames never run after that load), presses -> nothing
    sim_init(&m, 3); m.o.now = S(100); anchor(&m, 0); anchor(&m, 2); anchor(&m, 1); sim_run(&m, 200, 30, 30);
    anchor(&m, 0); sim_run(&m, 205, 30, 0); anchor(&m, 2); anchor(&m, 1); sim_run(&m, 220, 30, 0); press(&m); sim_run(&m, 300, 30, 0);
    CHECK(!m.fired[HW_FREEZE], "menu after a level: fired %d", m.fired[HW_FREEZE]);
    // i) the budget: max 1 automatic report -> R1 on map #2 reports, R1 on map #3 (later) does not
    sim_init(&m, 1); m.o.now = S(100); anchor(&m, 0); anchor(&m, 2); anchor(&m, 1);
    sim_run(&m, 110, 30, 0); anchor(&m, 0); anchor(&m, 2); sim_run(&m, 111, 30, 0); press(&m); sim_run(&m, 130, 30, 0);
    anchor(&m, 1); anchor(&m, 0); anchor(&m, 2); sim_run(&m, 200, 30, 0); press(&m); sim_run(&m, 300, 30, 0);
    CHECK(m.fired[HW_LOADSCREEN] == 1, "budget 1: fired %d", m.fired[HW_LOADSCREEN]);
    // j) requests: each one reports, up to 20
    sim_init(&m, 0); m.o.now = S(100);
    for (int i = 0; i < 25; i++) { m.o.request = 1; sim_run(&m, 100 + i + 1, 30, 0); }
    CHECK(m.fired[HW_REQUEST] == 20 && !m.fired[HW_LOADSCREEN], "requests: %d (want 20)", m.fired[HW_REQUEST]);
}

// ---- 2. the report body on real HLE waits ----
static _Atomic uint32_t g_lockword, g_wtag; static _Atomic int g_blocked_ret = -99;
static void *blocker(void *arg) {
    (void)arg;
    const uint32_t tag = svc_thread_main_init(); atomic_store(&g_wtag, tag);
    { static _Atomic uint32_t dummy; uint64_t r0[8] = {(uint64_t)(uintptr_t)&dummy}; svc_thread(0x1B, r0); }   // the SVC path's lazy statics (DM_HANDOFF) set here, before the lock wait (TSan: the main thread's unlock reads them later)
    uint64_t r[8] = {0x1234, (uint64_t)(uintptr_t)&g_lockword, tag};   // ArbitrateLock(owner 0x1234, addr, my tag): the word says 0x1234 | waiters
    svc_thread(0x1A, r);
    atomic_store(&g_blocked_ret, (int)r[0]);
    return NULL;
}
static char *slurp(const char *p) {
    FILE *f = fopen(p, "r"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1); if (!b) { fclose(f); return NULL; }
    size_t k = fread(b, 1, (size_t)n, f); b[k] = 0; fclose(f); return b;
}
static void test_report(const char *dir) {
    atomic_store(&g_lockword, 0x1234u | 0x40000000u);
    pthread_t th; pthread_create(&th, NULL, blocker, NULL);
    for (int i = 0; i < 200 && !atomic_load(&g_wtag); i++) usleep(5000);
    // the watch starts with the shell loaded (launch / map / load #1), then an R1 stop: launch #2, map #2, a press, no load #2;
    // the watch thread itself must notice it (DM_HANG_WATCH_S=1)
    atomic_store(&a_n[0], 1); atomic_store(&a_n[1], 1); atomic_store(&a_n[2], 1); atomic_store(&a_t[2], now_ns()); atomic_store(&h_edges, 4);
    char p[600]; snprintf(p, sizeof p, "%s/hangwatch.txt", dir); remove(p);
    setenv("DM_RUNTIME_DIR", dir, 1); setenv("DM_HANG_WATCH_S", "1", 1); setenv("DM_HANG_WATCH_SAMPLES", "3", 1); setenv("DM_HANG_WATCH_GAP_MS", "50", 1);
    dm_hangwatch_start();
    for (int i = 0; i < 8; i++) { atomic_fetch_add(&c_presents, 30); usleep(50000); }   // a look or two of the shell; the blocker sits in its wait meanwhile
    const uint64_t t = now_ns();
    atomic_store(&a_n[0], 2); atomic_store(&a_t[2], t - S(3)); atomic_store(&a_n[2], 2);
    atomic_store(&h_edge_ns, t); atomic_store(&h_reads, 1000); atomic_store(&h_edges, 5);
    // presents go on, the edge stays: the report comes ~1 s after the press (+ a look of 250 ms + the report itself)
    char *txt = NULL;
    for (int i = 0; i < 80; i++) {
        atomic_fetch_add(&c_presents, 30); usleep(50000);
        free(txt); txt = slurp(p);
        if (txt && strstr(txt, "==== end of report #1")) break;
    }
    CHECK(txt && strstr(txt, "load screen: a button press"), "the watch thread wrote no load-screen report to %s", p);
    if (txt) {
        char lw[160]; snprintf(lw, sizeof lw, "wait: lock (ArbitrateLock) addr %#llx tag %#x owner 0x1234 (not a guest thread)", (unsigned long long)(uintptr_t)&g_lockword, atomic_load(&g_wtag));
        CHECK(strstr(txt, lw) != NULL, "no line \"%s\"", lw);
        CHECK(strstr(txt, ", no timeout") != NULL, "no 'no timeout'");
        char ops[120]; snprintf(ops, sizeof ops, "L a=%#llx", (unsigned long long)(uintptr_t)&g_lockword);
        CHECK(strstr(txt, ops) != NULL, "the thread's own ops miss \"%s\"", ops);
        char sm[60]; snprintf(sm, sizeof sm, "thread %#x #0: pc ", atomic_load(&g_wtag));
        CHECK(strstr(txt, sm) != NULL, "no register sample \"%s\"", sm);
        char rep[60]; snprintf(rep, sizeof rep, "thread %#x #1: =", atomic_load(&g_wtag));
        CHECK(strstr(txt, rep) != NULL, "a thread asleep in the same wait should sample the same ('%s')", rep);
        CHECK(strstr(txt, "same wait") != NULL, "progress: no 'same wait'");
        CHECK(strstr(txt, "anchors: launch #2") != NULL && strstr(txt, "map #2") != NULL && strstr(txt, "load #1") != NULL, "anchors line");
        CHECK(strstr(txt, "input: 5 press edges") != NULL, "input line");
        CHECK(strstr(txt, "== sync history of the blocked addresses") != NULL && strstr(txt, "L a=") != NULL && strstr(txt, "job trace: (test stub)") != NULL, "the older printers into the file");
        CHECK(strstr(txt, "G (the HLE scheduler lock): free") != NULL, "G line");
        CHECK(strstr(txt, "load screen loop: not this build") != NULL, "the load screen loop line (no main image here: not read)");
        const char *s1 = strstr(txt, "==== hangwatch report #1"), *s2 = s1 ? strstr(s1 + 1, "==== hangwatch report #2") : NULL;
        CHECK(s1 && !s2, "exactly one automatic report for one stop");
    }
    CHECK(atomic_load(&s_parks) >= 3, "parks %d (want >= 3: 3 rounds of the blocked thread)", atomic_load(&s_parks));
    // a request file -> one more report
    char rq[600]; snprintf(rq, sizeof rq, "%s/hangwatch.req", dir); FILE *f = fopen(rq, "w"); if (f) fclose(f);
    for (int i = 0; i < 60; i++) { usleep(50000); free(txt); txt = slurp(p); if (txt && strstr(txt, "==== end of report #2")) break; }
    CHECK(txt && strstr(txt, "request file (report on demand #1)") != NULL, "no report on request");
    CHECK(access(rq, F_OK) != 0, "the request file was not removed");
    free(txt);
    // release the waiter: ArbitrateUnlock hands it the lock
    uint64_t r[8] = {(uint64_t)(uintptr_t)&g_lockword}; svc_thread(0x1B, r);
    pthread_join(th, NULL);
    CHECK(atomic_load(&g_blocked_ret) == 0 && atomic_load(&g_lockword) == atomic_load(&g_wtag), "the waiter got the lock after the reports (ret %d word %#x)", atomic_load(&g_blocked_ret), atomic_load(&g_lockword));
}

int main(int argc, char **argv) {
    test_step();
    const char *dir = argc > 1 ? argv[1] : ".";
    mkdir(dir, 0755);
    test_report(dir);
    printf("etr_hangwatch_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
