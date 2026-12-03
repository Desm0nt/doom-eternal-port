// [ETERNAL 6.8 3.12] DM_GAME_PCPROF: CPU-time sampler of the game's threads (what and why: hle_etr_gprof.h).
// Safety of the handler: no locks, no allocation; it writes into its own thread's ring (one producer) and reads the frame chain only
// through process_vm_readv (a bad frame pointer gives EFAULT, never a fault). The timers count CPU time, so a sleeping thread gets
// no signal; a thread entering a timed sleep at the moment a tick lands may see EINTR once (SA_RESTART set; diagnostic, off by default).
#include "dm.h"
#include "hle_etr_gprof.h"
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#ifndef sigev_notify_thread_id
#define sigev_notify_thread_id _sigev_un._tid
#endif

uint64_t etr_vkn_frame_presents(void) __attribute__((weak));   // hle_etr_vkn_frame.c: presents so far (ms a frame)
int etr_gfast_phase(void) __attribute__((weak));                 // hle_etr_gfast.c: the live A/B phase (0 = originals, 1 = ours)

// ---- pure parts (the host test calls them) ----
uint32_t etr_gprof_code(const etr_gp_ranges *r, uint64_t a) {
    for (int t = 0; t < ETR_GP_NTAG; t++)
        if (a >= r->lo[t] && a < r->hi[t] && a - r->lo[t] < (1u << ETR_GP_TAG_SHIFT)) return (uint32_t)t << ETR_GP_TAG_SHIFT | (uint32_t)(a - r->lo[t]);
    return (uint32_t)ETR_GP_NONE << ETR_GP_TAG_SHIFT;
}

void etr_gprof_fill(etr_gp_rec *o, const etr_gp_ranges *r, uint64_t pc, uint64_t lr, uint64_t fp, uint64_t sp, uint64_t span, etr_gp_read16 rd) {
    o->kind = ETR_GP_REC_SAMPLE; o->pc = etr_gprof_code(r, pc);
    int n = 0;
    o->ra[n++] = etr_gprof_code(r, lr);
    uint64_t prev = sp;
    while (n < ETR_GP_DEPTH && fp && !(fp & 7) && fp >= prev && fp - sp < span) {
        uint64_t fr[2];
        if (!rd(fp, fr)) break;
        if (!fr[1]) break;
        o->ra[n++] = etr_gprof_code(r, fr[1] & 0x00ffffffffffffffull);   // (a tag byte, if any, off)
        prev = fp + 16; fp = fr[0];
    }
    o->n = (uint16_t)n;
    for (int k = n; k < ETR_GP_DEPTH; k++) o->ra[k] = (uint32_t)ETR_GP_NONE << ETR_GP_TAG_SHIFT;
}

int etr_gprof_is_guest_name(const char *c) {   // the host names guest threads g<id hex>p<prio>c<core> (thr_self_name)
    if (!c || c[0] != 'g') return 0;
    int i = 1; while ((c[i] >= '0' && c[i] <= '9') || (c[i] >= 'a' && c[i] <= 'f')) i++;
    return i > 1 && c[i] == 'p';
}

#if defined(__aarch64__) && !defined(DM_HOST_TEST)
#include <ucontext.h>
enum { MAXT = 128, RING = 2048 };   // 2048 x 48 B a running thread; the writer drains every 100 ms (100 samples at 1 kHz)
typedef struct {
    _Atomic uint32_t head, tail; _Atomic int live; int tid; timer_t tm; char comm[16];
    _Atomic uint64_t n_tag[ETR_GP_NTAG + 1], drop;
    etr_gp_rec *ring;
} gslot_t;
static gslot_t g_s[MAXT];
static etr_gp_ranges g_r;
static int g_mode, g_hz = 500, g_secs = 600, g_pid;
static _Atomic int g_stop;
static FILE *g_f;

static int rd16(uint64_t a, uint64_t out[2]) {
    struct iovec l = {out, 16}, rm = {(void *)(uintptr_t)a, 16};
    return syscall(SYS_process_vm_readv, g_pid, &l, 1, &rm, 1, 0) == 16;
}
static void on_prof(int sig, siginfo_t *si, void *uc_) {
    (void)sig;
    const int e = errno;
    const int s = si->si_value.sival_int;
    if (s >= 0 && s < MAXT && g_s[s].ring && !atomic_load_explicit(&g_stop, memory_order_relaxed)) {
        gslot_t *g = &g_s[s];
        const ucontext_t *uc = uc_;
        const uint32_t h = atomic_load_explicit(&g->head, memory_order_relaxed), t = atomic_load_explicit(&g->tail, memory_order_acquire);
        const uint64_t pc = uc->uc_mcontext.pc;
        const uint32_t pcode = etr_gprof_code(&g_r, pc); const unsigned tag = pcode >> ETR_GP_TAG_SHIFT;
        atomic_fetch_add_explicit(&g->n_tag[tag < ETR_GP_NTAG ? tag : ETR_GP_NTAG], 1, memory_order_relaxed);
        if (h - t >= RING) atomic_fetch_add_explicit(&g->drop, 1, memory_order_relaxed);
        else {
            etr_gp_rec *o = &g->ring[h % RING];
            etr_gprof_fill(o, &g_r, pc, uc->uc_mcontext.regs[30], uc->uc_mcontext.regs[29], uc->uc_mcontext.sp, 8u << 20, rd16);
            o->slot = (uint8_t)s;
            atomic_store_explicit(&g->head, h + 1, memory_order_release);
        }
    }
    errno = e;
}

static uint64_t mono_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull; }
static void put(const etr_gp_rec *r) { if (g_f) fwrite(r, sizeof *r, 1, g_f); }

static int arm(int s, int tid, const char *comm) {
    gslot_t *g = &g_s[s];
    if (!g->ring && !(g->ring = calloc(RING, sizeof(etr_gp_rec)))) return -1;
    struct sigevent ev; memset(&ev, 0, sizeof ev);
    ev.sigev_notify = SIGEV_THREAD_ID; ev.sigev_signo = SIGPROF; ev.sigev_value.sival_int = s; ev.sigev_notify_thread_id = tid;
    const clockid_t ck = (clockid_t)((~(unsigned)tid << 3) | 6);   // the thread's CPU clock (CPUCLOCK_SCHED | per thread)
    if (timer_create(ck, &ev, &g->tm)) return -1;
    const long ns = 1000000000L / g_hz;
    struct itimerspec it = {{ns / 1000000000L, ns % 1000000000L}, {ns / 1000000000L, ns % 1000000000L}};
    if (timer_settime(g->tm, 0, &it, NULL)) { timer_delete(g->tm); return -1; }
    g->tid = tid; strncpy(g->comm, comm, 15); g->comm[15] = 0; atomic_store(&g->live, 1);
    etr_gp_rec r; memset(&r, 0, sizeof r); r.kind = ETR_GP_REC_THREAD; r.slot = (uint8_t)s; r.pc = (uint32_t)tid; memcpy(r.ra, g->comm, 16); put(&r);
    return 0;
}

// [6.8] which threads: every thread that used >= 1 ms of CPU since the last scan (one of the game's threads keeps the app's name,
// "oometernal.port" in the Р7 waits, so a name filter would miss it); DM_GAME_PCPROF=2 keeps only the g1xxx names. Threads that never
// run never get a timer or a ring.
static struct { int tid; uint64_t ns; } g_seen[512];
static uint64_t task_cpu_ns(int tid) {
    char p[64]; snprintf(p, sizeof p, "/proc/self/task/%d/schedstat", tid);
    FILE *f = fopen(p, "r"); if (!f) return 0;
    unsigned long long ns = 0; if (fscanf(f, "%llu", &ns) != 1) ns = 0;
    fclose(f); return ns;
}
static int ran_since(int tid) {
    const uint64_t ns = task_cpu_ns(tid);
    int i = 0, fr = -1; for (; i < 512 && g_seen[i].tid != tid; i++) if (fr < 0 && !g_seen[i].tid) fr = i;
    if (i == 512) { if (fr >= 0) { g_seen[fr].tid = tid; g_seen[fr].ns = ns; } return 0; }
    const int r = ns >= g_seen[i].ns + 1000000ull; g_seen[i].ns = ns; return r;
}
static void scan_threads(void) {
    DIR *d = opendir("/proc/self/task"); if (!d) return;
    int seen[MAXT] = {0}; struct dirent *e; const int self = (int)syscall(SYS_gettid);
    while ((e = readdir(d))) {
        const int tid = atoi(e->d_name); if (tid <= 0 || tid == self) continue;
        int s = 0; for (; s < MAXT; s++) if (atomic_load(&g_s[s].live) && g_s[s].tid == tid) break;
        if (s < MAXT) { seen[s] = 1; continue; }
        if (!ran_since(tid)) continue;
        char p[64], comm[32] = {0}; snprintf(p, sizeof p, "/proc/self/task/%d/comm", tid);
        FILE *f = fopen(p, "r"); if (!f) continue;
        if (!fgets(comm, sizeof comm, f)) comm[0] = 0;
        fclose(f); comm[strcspn(comm, "\n")] = 0;
        if (g_mode == 2 && !etr_gprof_is_guest_name(comm)) continue;
        for (s = 0; s < MAXT; s++) if (!atomic_load(&g_s[s].live) && !g_s[s].tid) break;   // a never-used slot (a dead thread's ring may still drain)
        if (s == MAXT) continue;
        if (!arm(s, tid, comm)) seen[s] = 1;
    }
    closedir(d);
    for (int s = 0; s < MAXT; s++) if (atomic_load(&g_s[s].live) && !seen[s]) { timer_delete(g_s[s].tm); atomic_store(&g_s[s].live, 0); }   // exited
}

static void drain(void) {
    for (int s = 0; s < MAXT; s++) {
        gslot_t *g = &g_s[s]; if (!g->ring) continue;
        const uint32_t h = atomic_load_explicit(&g->head, memory_order_acquire); uint32_t t = atomic_load_explicit(&g->tail, memory_order_relaxed);
        for (; t != h; t++) put(&g->ring[t % RING]);
        atomic_store_explicit(&g->tail, t, memory_order_release);
    }
}

static void census(uint64_t frames, uint64_t *p_tag, uint64_t p_frames) {
    static const char *const kn[ETR_GP_NTAG + 1] = {"main", "sdk", "libdm", "libc", "vulkan", "other", "unknown"};
    uint64_t tag[ETR_GP_NTAG + 1] = {0}, drop = 0;
    typedef struct { int s; uint64_t n, m; } top_t; top_t tp[MAXT]; int nt = 0;
    for (int s = 0; s < MAXT; s++) {
        if (!g_s[s].tid) continue;
        uint64_t n = 0, m = atomic_load(&g_s[s].n_tag[ETR_GP_MAIN]);
        for (int k = 0; k <= ETR_GP_NTAG; k++) { const uint64_t v = atomic_load(&g_s[s].n_tag[k]); tag[k] += v; n += v; }
        drop += atomic_load(&g_s[s].drop);
        tp[nt].s = s; tp[nt].n = n; tp[nt].m = m; nt++;
    }
    const double df = frames > p_frames ? (double)(frames - p_frames) : 1.0, per = 1000.0 / g_hz;   // ms a sample
    char b[1400]; int o = 0;
    o += snprintf(b + o, sizeof b - (size_t)o, "[gprof] 6.8/10s (CPU time of the %s, ms a frame over %.0f frames; %d Hz a thread): by module",
                  g_mode == 2 ? "game's g1xxx threads" : "threads that run", df, g_hz);
    for (int k = 0; k <= ETR_GP_NTAG; k++) { const uint64_t d = tag[k] - p_tag[k]; if (d) o += snprintf(b + o, sizeof b - (size_t)o, " %s %.2f", kn[k], d * per / df); p_tag[k] = tag[k]; }
    o += snprintf(b + o, sizeof b - (size_t)o, "; dropped %llu; threads (all / main) since the start:", (unsigned long long)drop);
    for (int i = 0; i < nt; i++) for (int j = i + 1; j < nt; j++) if (tp[j].n > tp[i].n) { top_t x = tp[i]; tp[i] = tp[j]; tp[j] = x; }
    for (int i = 0; i < nt && i < 10 && o < (int)sizeof b - 60; i++)
        o += snprintf(b + o, sizeof b - (size_t)o, " %s %llu/%llu", g_s[tp[i].s].comm, (unsigned long long)tp[i].n, (unsigned long long)tp[i].m);
    LOG("%s", b);
}

static void *writer(void *arg) {
    (void)arg;
    const uint64_t t0 = mono_ms(); uint64_t last_mark = 0, last_scan = 0, last_line = t0, p_tag[ETR_GP_NTAG + 1] = {0}, p_frames = 0;
    if (etr_vkn_frame_presents) p_frames = etr_vkn_frame_presents();
    for (;;) {
        struct timespec ts = {0, 100000000L}; nanosleep(&ts, NULL);
        const uint64_t t = mono_ms();
        if (t - last_scan >= 1000) { scan_threads(); last_scan = t; }
        drain();
        if (t - last_mark >= 1000) {
            etr_gp_rec r; memset(&r, 0, sizeof r); r.kind = ETR_GP_REC_MARK; r.pc = 0;
            uint64_t drop = 0; for (int s = 0; s < MAXT; s++) drop += atomic_load(&g_s[s].drop);
            const uint64_t fr = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0;
            r.ra[0] = (uint32_t)t; r.ra[1] = (uint32_t)(t >> 32); r.ra[2] = (uint32_t)fr; r.ra[3] = etr_gfast_phase ? (uint32_t)etr_gfast_phase() : 0xffffffffu;
            r.ra[4] = (uint32_t)drop; r.ra[5] = (uint32_t)(1000000 / g_hz);
            put(&r); if (g_f) fflush(g_f); last_mark = t;
        }
        if (t - last_line >= 10000) { const uint64_t fr = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0; census(fr, p_tag, p_frames); p_frames = fr; last_line = t; }
        if ((int64_t)(t - t0) >= (int64_t)g_secs * 1000) break;
    }
    atomic_store(&g_stop, 1);
    for (int s = 0; s < MAXT; s++) if (atomic_load(&g_s[s].live)) { timer_delete(g_s[s].tm); atomic_store(&g_s[s].live, 0); }
    drain();
    if (g_f) { fclose(g_f); g_f = NULL; }
    LOG("[gprof] 6.8: %d s done: timers stopped, file closed", g_secs);
    return NULL;
}

static void range_of(const char *needle, int tag) {   // the lowest and highest mapping of a library (all its segments)
    FILE *f = fopen("/proc/self/maps", "r"); if (!f) return;
    char ln[512]; uint64_t lo = ~0ull, hi = 0;
    while (fgets(ln, sizeof ln, f)) {
        if (!strstr(ln, needle)) continue;
        unsigned long long a, b; if (sscanf(ln, "%llx-%llx", &a, &b) != 2) continue;
        if (a < lo) lo = a;
        if (b > hi) hi = b;
    }
    fclose(f);
    if (hi > lo) { g_r.lo[tag] = lo; g_r.hi[tag] = hi; }
}
#endif

static int g_on;
int etr_gprof_on(void) { return g_on; }

int etr_gprof_install(uint8_t *main_base, uint64_t main_size) {
    const char *e = getenv("DM_GAME_PCPROF");
    const int mode = e && *e ? atoi(e) : 0;
    if (mode != 1 && mode != 2) return 0;
#if defined(__aarch64__) && !defined(DM_HOST_TEST)
    static _Atomic int once; if (atomic_exchange(&once, 1)) return 0;   // one writer, one file
    g_mode = mode; g_pid = getpid();
    if ((e = getenv("DM_GAME_PCPROF_HZ")) && *e) { g_hz = atoi(e); if (g_hz < 50) g_hz = 50; if (g_hz > 4000) g_hz = 4000; }
    if ((e = getenv("DM_GAME_PCPROF_S")) && *e) { g_secs = atoi(e); if (g_secs < 10) g_secs = 10; }
    g_r.lo[ETR_GP_MAIN] = (uint64_t)(uintptr_t)main_base; g_r.hi[ETR_GP_MAIN] = (uint64_t)(uintptr_t)main_base + main_size;
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "sdk") && g_mod[i].base) { g_r.lo[ETR_GP_SDK] = (uint64_t)(uintptr_t)g_mod[i].base; g_r.hi[ETR_GP_SDK] = g_r.lo[ETR_GP_SDK] + g_mod[i].size; }
    range_of("libdm.so", ETR_GP_DM); range_of("/libc.so", ETR_GP_LIBC); range_of("vulkan", ETR_GP_VK); range_of("linker64", ETR_GP_OTHER);
    char path[1024]; const char *fe = getenv("DM_GAME_PCPROF_FILE"), *dir = getenv("DM_RUNTIME_DIR");
    if (fe && *fe) snprintf(path, sizeof path, "%s", fe); else snprintf(path, sizeof path, "%s/gprof.bin", dir && *dir ? dir : ".");
    if (!(g_f = fopen(path, "wb"))) { LOG(RED "[gprof] 6.8: cannot write %s (errno %d): off", path, errno); return -1; }
    // header: "GPRF" v1, then the ranges (main first: the tool subtracts nothing, codes are offsets already)
    const uint32_t hdr[4] = {0x46525047u, 1u, (uint32_t)sizeof(etr_gp_rec), (uint32_t)g_hz};
    fwrite(hdr, sizeof hdr, 1, g_f); fwrite(&g_r, sizeof g_r, 1, g_f); fflush(g_f);
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = on_prof; sa.sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK; sigemptyset(&sa.sa_mask);
    if (sigaction(SIGPROF, &sa, NULL)) { LOG(RED "[gprof] 6.8: sigaction errno %d: off", errno); fclose(g_f); g_f = NULL; return -1; }
    pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &at, writer, NULL)) { LOG(RED "[gprof] 6.8: no writer thread: off"); fclose(g_f); g_f = NULL; return -1; }
    pthread_setname_np(th, "dm-gprof");
    g_on = 1;
    LOG("[gprof] 6.8: DM_GAME_PCPROF=%d: %d Hz of CPU time a thread (%s), %d s, file %s; main %#llx size %#llx, sdk %#llx, libdm %#llx; "
        "tools/game_hot.py makes the table", mode, g_hz, mode == 2 ? "the g1xxx threads" : "every thread that runs", g_secs, path,
        (unsigned long long)g_r.lo[0], (unsigned long long)main_size, (unsigned long long)g_r.lo[1], (unsigned long long)g_r.lo[2]);
    return 0;
#else
    (void)main_base; (void)main_size;
    LOG("[gprof] 6.8: DM_GAME_PCPROF=%d: arm64 builds only", mode);
    return 0;
#endif
}
