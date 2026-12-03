// [ETERNAL 6.2, 3.12] Host test of DM_NATIVE_SVC (hle_nsvc.c dm_svc_direct, the census, the shape check) with the real handlers:
// hle_svc.c (a copy with its arm64 counter reads made constants, etr_nsvc_test.sh), hle_thread.c, hle_nativeos.c, hle_os.c + hle_ntime.c,
// hle_svc_census.c. The arm64 entry (entry.S dm_svcd_*) and the block rewrite run in an emulator: nsvc_emu.py.
// Modes (argv[1]):
//   eq   - every SVC of the default set through the gate's C entry (svc_dispatch, what gate_dispatch calls) and through dm_svc_direct
//          from the same state: the same results (events: signal / reset / clear / wait with and without timeout, bad handles; sleeps
//          and yields; OutputDebugString; Map / UnmapPhysicalMemory in and outside the alias region; ArbitrateLock / Unlock);
//          a guest thread and the main thread ping-pong 4000 times on two kernel events, one side direct, the other through the gate
//          (no lost wake-up), then both direct; the emulated core counts back to the main thread alone; the census counts the direct
//          SVCs apart from the gate ones (gate SVCs of those numbers: only the ones made through svc_dispatch) and prints its lines;
//          the shape check on the real sdk.patched.bin (argv[2], optional): the 10 wrappers pass, the profiler copies do not.
//          [Р28] hle_svc.c's job watch: dm_jw_unhold (the held span taken out of a job wait), dm_guest_clock_frozen.
//   det  - DM_DETCLOCK=1000000: a SleepThread(5 ms) and a WaitSynchronization(timeout 5 ms) on another thread, direct and through the
//          gate, do not end while the guest clock is frozen (frames ticked meanwhile) and end after the thaw - the same both ways.
//   hold - the pause-menu hold (freeze reason 3): a direct SleepThread ends during the hold as through the gate (as before: the hold
//          stops the guest at its clock reads, not in its waits), and a clock read made after it waits until the release.
#include "hle.h"
#include "hle_nsvc.h"
#include "hle_svc_census.h"
#include <mach/mach.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int g_fail, g_pass;
#define CHECK(c, ...) do { if (c) g_pass++; else { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---- what the linked files need from the rest of the build ----
struct dm_flags g_flag; module_t g_mod[MAX_MOD]; int g_nmod;
pthread_key_t g_keytlr;
void crash_thread_init(void) {}
void guest_thread_init(void) {}
void crash_watch_frame(void) {}
void dm_doom_tick_diag(void) {}
void uimsg_subscribe(void (*f)(const char *, const char *, const char *)) { (void)f; }
void *guest_sym(const char *name) { (void)name; return NULL; }
module_t *module_of(const void *p) { (void)p; return NULL; }
void dm_prof_add(int id, uint64_t ns, uint64_t bytes) { (void)id; (void)ns; (void)bytes; }
void hlecount_census(double frames) { (void)frames; }
void hlecount_svc(int num) { (void)num; }
void dm_backtrace(uint64_t fp) { (void)fp; }
void dm_eternal_gprintf_patch(void *m) { (void)m; }
void dm_etr_jobs_patch(module_t *m) { (void)m; }
void dm_etr_jobs2_patch(module_t *m) { (void)m; }   // [relmods] hle_etr_jobs2.c (jobs2 3.12 added the call in hle_svc.c; this test does not link it)
int dm_etr_wide_pool_add(void) { return 0; }   // [defaults 3.12] hle_etr_wide.c (wide 3.12 added the calls in hle_svc.c; this test does not link it)
void dm_etr_wide_patch(uint8_t *base, size_t size) { (void)base; (void)size; }
void dm_guest_write_prepare(void *p, size_t n) { (void)p; (void)n; }
void dm_nvn_alias_remapped(const void *p, size_t n, int apply) { (void)p; (void)n; (void)apply; }
int dm_nvn_phys_live(const void *p, size_t n) { (void)p; (void)n; return 0; }
uint64_t svc_host_call(int num, uint64_t *regs) { (void)num; (void)regs; return 0; }
uint32_t arc4random(void) { return 4; }
void arc4random_buf(void *p, size_t n) { memset(p, 4, n); }
pid_t pthread_gettid_np(pthread_t t) { (void)t; return gettid(); }
void *pthread_get_stackaddr_np(pthread_t t) { (void)t; return NULL; }
size_t pthread_get_stacksize_np(pthread_t t) { (void)t; return 0; }
kern_return_t task_threads(mach_port_t task, thread_act_array_t *out, mach_msg_type_number_t *n) { (void)task; *out = NULL; *n = 0; return KERN_FAILURE; }
kern_return_t thread_info(thread_act_t t, int flavor, thread_info_t out, mach_msg_type_number_t *count) { (void)t; (void)flavor; (void)out; (void)count; return KERN_FAILURE; }
kern_return_t thread_suspend(thread_act_t t) { (void)t; return KERN_FAILURE; }
kern_return_t thread_resume(thread_act_t t) { (void)t; return KERN_FAILURE; }
kern_return_t thread_get_state(thread_act_t t, int flavor, thread_state_t out, mach_msg_type_number_t *count) { (void)t; (void)flavor; (void)out; (void)count; return KERN_FAILURE; }

uint64_t svc_dispatch(int num, uint64_t *regs, uint64_t orig_addr);   // hle_svc.c: the gate's C entry (gate_dispatch -> here)
int svc_thread(int num, uint64_t *regs);
uint32_t svc_thread_main_init(void);
int dm_thread_vrun(int c);
void guest_clock_freeze_for(int reason, int on);
void guest_clock_read_wait(void);
void dm_guest_frame_tick(void);
uint64_t dm_jw_unhold(uint64_t tick, uint64_t h0, uint64_t h1);   // hle_svc.c [Р28]
int dm_guest_clock_frozen(void);
int dm_detclock_enabled(void);

// one SVC both ways
static uint64_t call(int direct, int num, uint64_t *r) { return direct ? dm_svc_direct(num, r) : svc_dispatch(num, r, 0); }
static uint64_t sv(int direct, int num, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t *out1) {
    uint64_t r[32] = {a0, a1, a2, a3}; for (int k = 19; k <= 28; k++) r[k] = 0x1900 + (uint64_t)k; r[30] = 0x7777;
    const uint64_t v = call(direct, num, r); if (out1) *out1 = r[1];
    return v;
}
static uint64_t now_mono(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static void msleep(int ms) { struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000}; nanosleep(&ts, 0); }

// guest threads (as etr_nos_test.c): dm_thread_enter, called by hle_thread.c's thread_main, runs fn(idx), then ExitThread
typedef struct { void (*fn)(int); int idx; uint8_t pad[0x400]; } garg_t;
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
    uint64_t r[32] = {0}; svc_thread(0x0A, r);
    abort();
}
static garg_t g_ga[8];
static uint32_t spawn(void (*fn)(int), int idx) {
    g_ga[idx].fn = fn; g_ga[idx].idx = idx;
    uint64_t r[32] = {0, 0x1000, (uint64_t)(uintptr_t)&g_ga[idx], 0, 44, (uint64_t)(int64_t)-2}; svc_thread(0x08, r);
    uint64_t m[32] = {r[1], (uint64_t)(int64_t)-3, 7}; svc_thread(0x0F, m);
    uint64_t s[32] = {r[1]}; svc_thread(0x09, s);
    return (uint32_t)r[1];
}
static void events(uint32_t *w, uint32_t *rd) { uint64_t r[32] = {0}; svc_dispatch(0x45, r, 0); *w = (uint32_t)r[1]; *rd = (uint32_t)r[2]; }

// ---- eq ----
enum { PINGS = 4000 };
static uint32_t g_ping_w, g_ping_r, g_pong_w, g_pong_r; static _Atomic int g_pinged, g_mode;
static void ponger(int i) {
    (void)i;
    for (int k = 0; k < PINGS; k++) {
        const int d = atomic_load(&g_mode) & 1;   // this side: direct in mode 1 and 3
        uint64_t idx = 9; const uint32_t h[1] = {g_ping_r};
        const uint64_t w = sv(d, 0x18, 0, (uint64_t)(uintptr_t)h, 1, (uint64_t)-1, &idx);
        if (w || idx) { printf("FAIL ponger wait %#llx idx %llu\n", (unsigned long long)w, (unsigned long long)idx); g_fail++; }
        sv(d, 0x17, g_ping_r, 0, 0, 0, NULL);   // ResetSignal (auto-clear, as the SDK's SystemEvent)
        atomic_fetch_add(&g_pinged, 1);
        sv(!d, 0x11, g_pong_w, 0, 0, 0, NULL);
    }
}
static void mode_eq(const char *img_path) {
    dm_svc_census(1);   // starts the window
    uint32_t hw, hr; events(&hw, &hr);
    uint64_t res[2][32]; memset(res, 0, sizeof res);
    for (int d = 0; d < 2; d++) {
        uint64_t *o = res[d], x = 0; int n = 0; uint32_t bad[1] = {0x1fff};
        o[n++] = sv(d, 0x17, hr, 0, 0, 0, NULL);                     // ResetSignal, clear: bad state
        o[n++] = sv(d, 0x11, hw, 0, 0, 0, NULL);                     // SignalEvent
        o[n++] = sv(d, 0x17, hr, 0, 0, 0, NULL);                     // ResetSignal: 0
        o[n++] = sv(d, 0x17, hr, 0, 0, 0, NULL);                     // again: bad state
        o[n++] = sv(d, 0x11, hr, 0, 0, 0, NULL);                     // SignalEvent on the read end: bad handle
        o[n++] = sv(d, 0x17, hw, 0, 0, 0, NULL);                     // ResetSignal on the write end: bad handle
        o[n++] = sv(d, 0x11, hw, 0, 0, 0, NULL); o[n++] = sv(d, 0x12, hw, 0, 0, 0, NULL);   // signal, ClearEvent (write end)
        o[n++] = sv(d, 0x12, hr, 0, 0, 0, NULL);                     // ClearEvent (read end)
        const uint32_t h[2] = {hr, hr};
        o[n++] = sv(d, 0x18, 0, (uint64_t)(uintptr_t)h, 1, 0, &x); o[n++] = x;          // WaitSynchronization, clear, timeout 0
        o[n++] = sv(d, 0x18, 0, (uint64_t)(uintptr_t)h, 1, 2000000, &x);               // clear, 2 ms: timeout
        o[n++] = sv(d, 0x11, hw, 0, 0, 0, NULL);
        o[n++] = sv(d, 0x18, 0, (uint64_t)(uintptr_t)h, 2, 0, &x); o[n++] = x;          // signaled: 0, index 0
        o[n++] = sv(d, 0x18, 0, (uint64_t)(uintptr_t)bad, 1, 0, &x);                    // a bad handle
        o[n++] = sv(d, 0x12, hw, 0, 0, 0, NULL);
        const uint64_t t0 = now_mono();
        sv(d, 0x0B, 0, 0, 0, 0, NULL); sv(d, 0x0B, (uint64_t)-1, 0, 0, 0, NULL); sv(d, 0x0B, (uint64_t)-2, 0, 0, 0, NULL);   // yields
        sv(d, 0x0B, 30000, 0, 0, 0, NULL); sv(d, 0x0B, 1000000, 0, 0, 0, NULL);
        const uint64_t dt = now_mono() - t0;
        CHECK(dt >= 1030000 && dt < 200000000, "%s: SleepThread 30 us + 1 ms took %.3f ms", d ? "direct" : "gate", dt / 1e6);
        static const char msg[] = "hello"; o[n++] = sv(d, 0x27, (uint64_t)(uintptr_t)msg, 5, 0, 0, NULL);
        uint64_t A = 0, cap = 0; { uint64_t r[32] = {0, 2}; svc_dispatch(0x29, r, 0); A = r[1]; uint64_t q[32] = {0, 3}; svc_dispatch(0x29, q, 0); cap = q[1]; }
        uint8_t *p = (uint8_t *)(uintptr_t)(A + 0x200000 + (uint64_t)d * 0x100000);
        o[n++] = sv(d, 0x2C, (uint64_t)(uintptr_t)p, 0x40000, 0, 0, NULL);               // MapPhysicalMemory
        memset(p, 0x5A, 0x40000);
        o[n++] = sv(d, 0x2D, (uint64_t)(uintptr_t)p, 0x40000, 0, 0, NULL);               // UnmapPhysicalMemory
        o[n++] = sv(d, 0x2C, (uint64_t)(uintptr_t)p, 0x40000, 0, 0, NULL);
        int nz = 0; for (int i = 0; i < 0x40000; i++) nz += p[i] != 0;
        o[n++] = (uint64_t)nz;                                                          // mapped again: zero
        o[n++] = sv(d, 0x2D, (uint64_t)(uintptr_t)p, 0x40000, 0, 0, NULL);
        o[n++] = sv(d, 0x2C, A + cap + 0x10000, 0x1000, 0, 0, NULL);                      // outside the alias region: 0xD401
        static _Alignas(8) uint32_t lockw; lockw = 0;
        o[n++] = sv(d, 0x1A, 0x1001, (uint64_t)(uintptr_t)&lockw, 0x1001, 0, NULL);     // ArbitrateLock, no waiter bit: returns at once
        o[n++] = sv(d, 0x1B, (uint64_t)(uintptr_t)&lockw, 0, 0, 0, NULL);               // ArbitrateUnlock, nobody waits: the word cleared
        o[n++] = lockw;
        CHECK(n < 32, "slots");
    }
    int same = !memcmp(res[0], res[1], sizeof res[0]);
    CHECK(same, "the gate and the direct path give the same results");
    if (!same) for (int i = 0; i < 32; i++) if (res[0][i] != res[1][i]) printf("  result %d: gate %#llx direct %#llx\n", i, (unsigned long long)res[0][i], (unsigned long long)res[1][i]);
    CHECK(res[0][0] == 0xFA01 && res[0][1] == 0 && res[0][2] == 0 && res[0][3] == 0xFA01 && res[0][4] == 0xE401 && res[0][9] == 0xEA01 && res[0][11] == 0xEA01 && res[0][13] == 0 && res[0][15] == 0xE401,
          "the event results are the kernel's (reset clear %#llx, wait clear %#llx, bad %#llx)", (unsigned long long)res[0][0], (unsigned long long)res[0][9], (unsigned long long)res[0][15]);
    // ping-pong: mode 0 both gate, 1 ponger direct / main gate, 2 ponger gate / main direct, 3 both direct
    events(&g_ping_w, &g_ping_r); events(&g_pong_w, &g_pong_r);
    for (int mode = 0; mode < 4; mode++) {
        atomic_store(&g_mode, mode); atomic_store(&g_pinged, 0);
        spawn(ponger, 1 + mode);
        const int md = (mode >> 1) & 1;
        for (int k = 0; k < PINGS; k++) {
            sv(md, 0x11, g_ping_w, 0, 0, 0, NULL);
            uint64_t idx = 9; const uint32_t h[1] = {g_pong_r};
            const uint64_t w = sv(md, 0x18, 0, (uint64_t)(uintptr_t)h, 1, 5000000000ull, &idx);
            if (w) { CHECK(0, "mode %d: pong %d of %d: wait %#llx", mode, k, PINGS, (unsigned long long)w); break; }
            sv(md, 0x17, g_pong_r, 0, 0, 0, NULL);
        }
        for (int i = 0; i < 2000 && atomic_load(&g_pinged) < PINGS; i++) msleep(1);
        CHECK(atomic_load(&g_pinged) == PINGS, "mode %d: pinged %d of %d", mode, atomic_load(&g_pinged), PINGS);
        msleep(30);   // its ExitThread
    }
    const int vr = dm_thread_vrun(0) + dm_thread_vrun(1) + dm_thread_vrun(2) + dm_thread_vrun(3);
    CHECK(vr == 1, "emulated cores after the threads exited: %d running (want 1)", vr);
    // the census: direct apart from the gate
    uint64_t gate_n = 0, direct_n = 0;
    for (int s = 0; s < 16; s++) { gate_n += atomic_load(&dm_sc[s].svc_n[0x11]); direct_n += atomic_load(&dm_sc[s].svcd_n[0x11]); }
    // SignalEvent: eq 4 a path; ping-pong: main sends PINGS a mode (gate in 0, 1; direct in 2, 3), the ponger replies the other way
    // round (direct in 0, 2; gate in 1, 3)
    CHECK(gate_n == 4 + 4 * (uint64_t)PINGS && direct_n == 4 + 4 * (uint64_t)PINGS, "census: SignalEvent through the gate %llu, direct %llu (want %d each)",
          (unsigned long long)gate_n, (unsigned long long)direct_n, 4 + 4 * PINGS);
    dm_svc_census(100);
    // the shape check on the real image
    if (img_path) {
        FILE *f = fopen(img_path, "rb"); char tsv[1024]; snprintf(tsv, sizeof tsv, "%.*s.gates.tsv", (int)(strlen(img_path) - strlen(".patched.bin")), img_path);
        FILE *g = fopen(tsv, "r");
        CHECK(f && g, "open %s / %s", img_path, tsv);
        if (f && g) {
            fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
            uint8_t *img = malloc((size_t)sz); CHECK(fread(img, 1, (size_t)sz, f) == (size_t)sz, "read");
            char line[256]; int ok = 0, plain = 0, out32 = 0, refused_copies = 0, copies = 0;
            while (fgets(line, sizeof line, g)) {
                unsigned long ret, orig; char kind[16]; int num;
                if (sscanf(line, "%lx %15s %d %lx", &ret, kind, &num, &orig) != 4 || strcmp(kind, "svc")) continue;
                const int k = dm_nsvc_shape((const uint32_t *)(img + orig), (const uint32_t *)(img + ret), num);
                if (orig < 0x396000) { copies++; refused_copies += k < 0; continue; }
                if (!dm_nsvc_wanted(num)) continue;
                ok += k > 0; plain += k == DM_NSVC_PLAIN; out32 += k == DM_NSVC_OUT32;
                CHECK(k == (num == 0x18 ? DM_NSVC_OUT32 : DM_NSVC_PLAIN), "svc %#x: shape %d", num, k);
            }
            CHECK(ok == 10 && plain == 9 && out32 == 1, "the default set in the image: %d pass (%d plain, %d out value)", ok, plain, out32);
            CHECK(copies > 10 && refused_copies == copies, "the profiler's intercept copies: %d of %d refused", refused_copies, copies);
            free(img);
        }
        if (f) fclose(f);
        if (g) fclose(g);
    }
    uint32_t w[5]; const uint64_t to = 0x0000712345678ABCull; dm_nsvc_words(w, to);
    uint64_t back = 0; for (int i = 0; i < 4; i++) back |= (uint64_t)((w[i] >> 5) & 0xFFFF) << (16 * i);
    CHECK(back == to && (w[0] & 0xFF80001F) == 0xD2800010 && (w[1] & 0xFFE0001F) == 0xF2A00010 && (w[2] & 0xFFE0001F) == 0xF2C00010 && (w[3] & 0xFFE0001F) == 0xF2E00010 && w[4] == 0xD61F0200,
          "movz / movk x16 / br x16 words (%#llx)", (unsigned long long)back);
    // [Р28] the job watch's held span: a wait that began before a hold moves on by it, one that began inside counts from its end
    CHECK(dm_jw_unhold(0, 100, 200) == 0 && dm_jw_unhold(50, 100, 200) == 150 && dm_jw_unhold(150, 100, 200) == 200 && dm_jw_unhold(100, 100, 200) == 200 &&
          dm_jw_unhold(250, 100, 200) == 250 && dm_jw_unhold(50, 200, 200) == 50, "dm_jw_unhold");
    CHECK(!dm_guest_clock_frozen(), "not frozen"); guest_clock_freeze_for(2, 1); CHECK(dm_guest_clock_frozen(), "frozen (keyboard)"); guest_clock_freeze_for(2, 0);
    CHECK(!dm_guest_clock_frozen(), "thawed");
    CHECK(dm_nsvc_branch(0x1000, 0x800) == 0x17FFFE00 && dm_nsvc_branch(0x1000, 0x1010) == 0x14000004, "b encoding");
}

// ---- det / hold: waits on another thread ----
static uint32_t g_ev_w, g_ev_r; static _Atomic int g_done[4]; static _Atomic uint64_t g_res[4];
static void sleeper(int i) {   // i: 1 direct sleep, 2 gate sleep, 3 direct timed wait, 4 gate timed wait
    const int d = i & 1;
    if (i <= 2) { sv(d, 0x0B, 5000000, 0, 0, 0, NULL); atomic_store(&g_res[i - 1], 0); }
    else { const uint32_t h[1] = {g_ev_r}; uint64_t idx; atomic_store(&g_res[i - 1], sv(d, 0x18, 0, (uint64_t)(uintptr_t)h, 1, 5000000, &idx)); }
    atomic_store(&g_done[i - 1], 1);
}
static void mode_det(void) {
    events(&g_ev_w, &g_ev_r);
    dm_guest_frame_tick();   // DM_DETCLOCK on from the first present
    CHECK(dm_detclock_enabled(), "DM_DETCLOCK on");
    guest_clock_freeze_for(1, 1);
    for (int i = 1; i <= 4; i++) spawn(sleeper, i);
    for (int k = 0; k < 40; k++) { dm_guest_frame_tick(); msleep(1); }   // 40 frames of 1 ms while frozen: the clock stands
    for (int i = 0; i < 4; i++) CHECK(!atomic_load(&g_done[i]), "frozen guest clock: wait %d (%s %s) ended", i + 1, i & 1 ? "gate" : "direct", i < 2 ? "SleepThread" : "WaitSynchronization");
    guest_clock_freeze_for(1, 0);
    for (int k = 0; k < 200 && !(atomic_load(&g_done[0]) && atomic_load(&g_done[1]) && atomic_load(&g_done[2]) && atomic_load(&g_done[3])); k++) { dm_guest_frame_tick(); msleep(1); }
    for (int i = 0; i < 4; i++) CHECK(atomic_load(&g_done[i]), "after the thaw: wait %d ended", i + 1);
    CHECK(atomic_load(&g_res[2]) == 0xEA01 && atomic_load(&g_res[3]) == 0xEA01, "the timed waits timed out on the guest clock (%#llx %#llx)", (unsigned long long)atomic_load(&g_res[2]), (unsigned long long)atomic_load(&g_res[3]));
    msleep(30);
}
static _Atomic int g_read_done;
static void hold_reader(int i) {   // a direct sleep during the hold ends; the clock read after it waits for the release
    (void)i;
    sv(1, 0x0B, 2000000, 0, 0, 0, NULL); atomic_store(&g_done[0], 1);
    sv(0, 0x0B, 2000000, 0, 0, 0, NULL); atomic_store(&g_done[1], 1);
    guest_clock_read_wait(); atomic_store(&g_read_done, 1);
}
static void mode_hold(void) {
    guest_clock_freeze_for(3, 1);
    spawn(hold_reader, 1);
    for (int k = 0; k < 300 && !atomic_load(&g_done[1]); k++) msleep(1);
    CHECK(atomic_load(&g_done[0]) && atomic_load(&g_done[1]), "sleeps during the hold end as before: direct %d, gate %d", atomic_load(&g_done[0]), atomic_load(&g_done[1]));
    msleep(30);
    CHECK(!atomic_load(&g_read_done), "the clock read after them waits while held");
    guest_clock_freeze_for(3, 0);
    for (int k = 0; k < 300 && !atomic_load(&g_read_done); k++) msleep(1);
    CHECK(atomic_load(&g_read_done), "the clock read goes on after the release");
    msleep(30);
}

int main(int argc, char **argv) {
    alarm(240);
    const char *mode = argc > 1 ? argv[1] : "eq";
    setenv("DM_SVC_CENSUS", "1", 1); setenv("DM_NATIVE_SVC", "1", 1); setenv("DM_ALIAS_KEEP_MB", "1", 1);
    if (!strcmp(mode, "det")) setenv("DM_DETCLOCK", "1000000", 1);
    pthread_key_create(&g_keytlr, NULL);
    svc_thread_main_init(); tlr_setup(15, 0x1001);
    CHECK(dm_nsvc_on(), "DM_NATIVE_SVC=1 resolved on");
    if (!strcmp(mode, "eq")) mode_eq(argc > 2 ? argv[2] : NULL);
    else if (!strcmp(mode, "det")) mode_det();
    else if (!strcmp(mode, "hold")) mode_hold();
    printf("etr_nsvc_test %s: %d passed, %d failed\n", mode, g_pass, g_fail);
    return g_fail ? 1 : 0;
}
