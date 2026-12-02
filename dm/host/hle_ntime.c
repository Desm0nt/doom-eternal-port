// [ETERNAL 6.3, 3.12] DM_NATIVE_TIME (default 1 on arm64 Linux / Android; 0 = every read takes the full gate as before).
//
// How Horizon does it: the system tick is the CPU's generic timer and user code reads it with `mrs xN, cntpct_el0` - one instruction,
// no kernel entry (nn::os::GetSystemTick is exactly that and `ret`). The rewriter (patch_nso.py site_gate) turns every such read into a
// gate block: stp x29, x30 / x30 = the thread slot's dm_gate / blr x30 / ldp / b back. dm_gate (entry.S) then saves x0..x30, q0..q31,
// nzcv, fpsr and fpcr (800 bytes), hashes the return point, calls guest_ns() (clock_gettime) and restores all of it: a few hundred ns a
// read for what Horizon does in a few cycles. 33 such sites in the SDK (GetSystemTick, GetSystemTickOrdered, the timed waits, the timer
// events, MultiWait); main reads the clock through nn::os::GetSystemTick / nnosGetSystemTick (Sys_Microseconds and the like).
//
// Now: at load the loader hands every cntpct / cntvct gate block to dm_ntime_patch_gates, which replaces the 4 words that load dm_gate
// from the thread slot with movz / movk x30, dm_tick_fast + 128 * N (N = the destination register; the block's own stp / blr / ldp / b
// stay, so the block still returns to the registered return point). dm_tick_fast_N (entry.S) saves two scratch registers, reads the
// state word: no "slow" bit -> xN = (CNTVCT x multiplier >> 32) - offset (the state re-read after the counter, retried if it changed) (19.2 MHz ticks, the guest's own frequency; the multiplier is
// 2^32 when CNTFRQ is 19.2 MHz as on Snapdragon, any other CNTFRQ - MediaTek 13 MHz, Exynos 26 MHz - is scaled) and returns; "slow"
// set -> it restores the two registers and branches to dm_gate with lr = the return point, i.e. exactly the old full gate.
// x29 is used as a scratch on the fast path only: the block's ldp x29, x30 restores it. No flag-setting instruction is used (an mrs does
// not change NZCV), no vector register is touched.
//
// The guest clock itself (hle_os.c) counts in these ticks while DM_NATIVE_TIME is on (guest_ns = ticks x 625 / 12), so a read through
// the fast path, through the gate and svc GetSystemTick and every host guest_ns() reader agree to the tick. Pause and freezes stay
// exact: any freeze reason (background, keyboard, pause-menu hold, test freeze) and DM_DETCLOCK publish the slow bit, so the reads go
// through the gate, which waits during the pause hold and returns the frozen value; unfreezing publishes the new offset in the same
// word (one atomic store: a reader never pairs an old offset with a new "fast" state). The game's own time scale (timescale cvar,
// adaptive tick) is computed by the game from these reads and is untouched.
//
// DM_TIME_CENSUS=1 (diagnostic, default 0): every read takes the gate and is counted per site; every 10 s one line
// "[time] census 10 s: N reads (R a second, F a frame over P presents), svc GetSystemTick S; sites: ...", and once at load the measured
// cost of one read both ways ("[time] one read: gate X ns, direct Y ns"), so the gain a frame is reads x (X - Y).
#include "hle.h"
#include "hle_ntime.h"
#include <errno.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <libkern/OSCacheControl.h>
#endif

_Atomic uint64_t dm_tick_state[2] = {DM_TICK_SLOW, UINT64_C(1) << 32};

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define NT_TICK_HZ 19200000ull
static pthread_once_t g_nt_once = PTHREAD_ONCE_INIT;
static int g_nt_on, g_nt_census;
static uint64_t g_nt_frq, g_nt_mul;

static inline uint64_t nt_counter(void) {
#if defined(__aarch64__)
    uint64_t v; __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(v) :: "memory"); return v;   // isb: not read ahead of the state the caller loaded
#else   // host tests: CLOCK_MONOTONIC in ns as a 1 GHz counter (exercises the scaling)
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}
static uint64_t nt_frequency(void) {
#if defined(__aarch64__)
    uint64_t f; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f)); return f;
#else
    return 1000000000ull;
#endif
}
static void nt_init(void) {
    const char *e = getenv("DM_NATIVE_TIME");
#if defined(__aarch64__) && defined(__linux__)
    int on = !(e && *e == '0');
#else
    int on = e && *e == '1';   // other hosts: only when asked (host tests); Apple builds keep the gate
#endif
    g_nt_frq = nt_frequency();
    if (on && (g_nt_frq < 1000000ull || g_nt_frq > 1000000000ull)) { LOG(RED "[time] DM_NATIVE_TIME: counter frequency %llu Hz is not usable: reads keep the full gate", (unsigned long long)g_nt_frq); on = 0; }
    g_nt_mul = g_nt_frq ? (uint64_t)((((unsigned __int128)NT_TICK_HZ << 32) + g_nt_frq / 2) / g_nt_frq) : UINT64_C(1) << 32;
    atomic_store(&dm_tick_state[1], g_nt_mul);
    g_nt_on = on;
    const char *c = getenv("DM_TIME_CENSUS"); g_nt_census = c && *c && *c != '0';
    LOG("[time] DM_NATIVE_TIME=%d (%s); counter %llu Hz -> guest 19.2 MHz ticks x %#llx / 2^32; DM_TIME_CENSUS=%d%s", on,
        on ? "the guest's counter reads skip the full gate: CNTVCT read in the rewritten block's routine, frozen / paused / DM_DETCLOCK clock -> the gate"
           : "every counter read takes the full gate (800-byte register save)",
        (unsigned long long)g_nt_frq, (unsigned long long)g_nt_mul, g_nt_census, g_nt_census ? " (census: every read takes the gate and is counted)" : "");
}
int dm_ntime_on(void) { pthread_once(&g_nt_once, nt_init); return g_nt_on; }
static int g_nt_bench;   // the load-time bench runs: the gate path is timed without the census counting
int dm_ntime_census_on(void) { pthread_once(&g_nt_once, nt_init); return g_nt_census && !g_nt_bench; }
uint64_t dm_ntime_raw(void) { return (uint64_t)(((unsigned __int128)nt_counter() * g_nt_mul) >> 32); }
uint64_t dm_ntime_tick_to_ns(uint64_t t) { return (uint64_t)((unsigned __int128)t * 625 / 12); }
uint64_t dm_ntime_ns_to_tick(uint64_t ns) { return (uint64_t)((unsigned __int128)ns * 12 / 625); }
void dm_ntime_publish(uint64_t lag, int slow) {
    atomic_store_explicit(&dm_tick_state[0], slow || !g_nt_on || (lag & DM_TICK_SLOW) ? DM_TICK_SLOW : lag, memory_order_release);
}

// ---- census (DM_TIME_CENSUS=1) ----
#define NT_SLOTS 4096
static _Atomic uint32_t g_hits[NT_SLOTS]; static _Atomic uint64_t g_site[NT_SLOTS], g_orig[NT_SLOTS];   // per gate slot: reads, return point, original site offset
static _Atomic uint64_t g_svc_hits, g_next_ns, g_win_ns0, g_win_fr0;
static double g_cost_gate_ns, g_cost_fast_ns;   // the load-time measurement (0 = not measured)
static void census_flush(uint64_t now) {
    uint64_t t0 = atomic_exchange(&g_win_ns0, now), f = dm_guest_frame(), f0 = atomic_exchange(&g_win_fr0, f);
    struct { uint32_t n; uint64_t ret, orig; } top[8] = {{0}}; uint64_t total = 0; unsigned nsites = 0;
    for (unsigned i = 0; i < NT_SLOTS; i++) {
        uint32_t n = atomic_exchange_explicit(&g_hits[i], 0, memory_order_relaxed); if (!n) continue;
        total += n; nsites++;
        uint64_t ret = atomic_load_explicit(&g_site[i], memory_order_relaxed), orig = atomic_load_explicit(&g_orig[i], memory_order_relaxed);
        for (int k = 0; k < 8; k++) if (n > top[k].n) { memmove(&top[k + 1], &top[k], (size_t)(7 - k) * sizeof top[0]); top[k].n = n; top[k].ret = ret; top[k].orig = orig; break; }
    }
    uint64_t svc = atomic_exchange(&g_svc_hits, 0); total += svc;
    const double s = (now - t0) / 1e9, fr = f > f0 ? (double)(f - f0) : 0;
    char buf[640]; int o = 0;
    for (int k = 0; k < 8 && top[k].n && o < (int)sizeof buf - 64; k++) {
        module_t *m = module_of((const void *)(uintptr_t)top[k].ret);
        o += snprintf(buf + o, sizeof buf - o, " %s+%#llx:%u", m ? m->name : "?", (unsigned long long)top[k].orig, top[k].n);   // the original mrs (gates.tsv column 4)
    }
    buf[o] = 0;
    LOG("[time] census %.1f s: %llu counter reads (%.0f a second, %.1f a frame over %.0f presents) at %u gate sites, svc GetSystemTick %llu; "
        "gate %.0f ns / direct %.0f ns a read -> DM_NATIVE_TIME=1 saves ~%.1f us a frame; busiest (site: reads):%s",
        s, (unsigned long long)total, s > 0 ? total / s : 0, fr > 0 ? total / fr : 0, fr, nsites, (unsigned long long)svc,
        g_cost_gate_ns, g_cost_fast_ns, fr > 0 && g_cost_gate_ns > 0 ? total / fr * (g_cost_gate_ns - g_cost_fast_ns) / 1000.0 : 0, buf);
}
static void census_tick(void) {
    uint64_t now = now_ns(), next = atomic_load_explicit(&g_next_ns, memory_order_relaxed);
    if (!next) { if (atomic_compare_exchange_strong(&g_next_ns, &next, now + 10000000000ull)) { atomic_store(&g_win_ns0, now); atomic_store(&g_win_fr0, dm_guest_frame()); } return; }
    if (now < next || !atomic_compare_exchange_strong(&g_next_ns, &next, now + 10000000000ull)) return;
    census_flush(now);
}
void dm_ntime_count_gate(unsigned slot, uint64_t ret, uint64_t orig) {
    slot &= NT_SLOTS - 1;
    atomic_fetch_add_explicit(&g_hits[slot], 1, memory_order_relaxed);
    if (!atomic_load_explicit(&g_site[slot], memory_order_relaxed)) { atomic_store_explicit(&g_orig[slot], orig, memory_order_relaxed); atomic_store_explicit(&g_site[slot], ret, memory_order_relaxed); }
    census_tick();
}
void dm_ntime_count_svc(void) { atomic_fetch_add_explicit(&g_svc_hits, 1, memory_order_relaxed); census_tick(); }

// ---- the gate blocks (loader.c register_gates) ----
#if defined(__aarch64__) && defined(__linux__)
extern char dm_tick_fast[];                        // entry.S: 29 routines, 128 bytes apart (x0..x28)
extern char dm_tick_bench_ret[];                   // entry.S: the bench loop's return point (registered as a cntpct gate of x0)
void dm_tick_bench(uint64_t n, const void *fn);    // entry.S
void dm_gate(void);
void gate_register(uint64_t ret_abs, const char *kind, int arg, uint64_t orig);
static double bench_ns(const void *fn, uint64_t n) {
    uint64_t t0 = now_ns(); dm_tick_bench(n, fn); return (now_ns() - t0) / (double)n;
}
// The cost of one read both ways, measured once at load (census only): the bench loop calls the routine exactly as a rewritten block
// does (stp x29, x30 / blr / ldp), through the full gate (registered return point) and through dm_tick_fast_x0 with the state cleared
static void census_bench(void) {
    static int done; if (done++) return;
    gate_register((uint64_t)(uintptr_t)dm_tick_bench_ret, "cntpct", 0, 0);
    (void)guest_ns();   // the clock set up (publishes the state)
    const uint64_t keep = atomic_load(&dm_tick_state[0]);
    atomic_store(&dm_tick_state[0], 0);
    bench_ns(dm_tick_fast, 2000); const double fast = bench_ns(dm_tick_fast, 50000);
    atomic_store(&dm_tick_state[0], keep);
    g_nt_bench = 1; bench_ns((const void *)dm_gate, 2000); const double gate = bench_ns((const void *)dm_gate, 50000); g_nt_bench = 0;
    g_cost_gate_ns = gate; g_cost_fast_ns = fast;
    LOG("[time] one counter read (load-time bench, 50000 each): full gate %.1f ns, direct %.1f ns", gate, fast);
}
#endif

// The loader's gate table rows of kind cntpct / cntvct of one module: ret = the block's return point (absolute), reg = the destination
// register of the original mrs. Every block whose words are the rewriter's site_gate shape gets its dm_gate load replaced; any other
// shape keeps the gate (counted in the line).
void dm_ntime_patch_gates(const char *mod, const uint64_t *ret, const int *reg, int n);
void dm_ntime_patch_gates(const char *mod, const uint64_t *ret, const int *reg, int n) {
    if (!n) return;
    if (!dm_ntime_on()) { LOG("[time] %s: %d counter-read gate blocks keep the full gate (DM_NATIVE_TIME=0 or not available)", mod, n); return; }
#if defined(__aarch64__) && defined(__linux__)
    if (g_nt_census) census_bench();   // before any guest thread runs (load time)
    const uintptr_t pg = (uintptr_t)getpagesize(); int done = 0, shape = 0, badreg = 0, prot = 0;
    for (int i = 0; i < n; i++) {
        uint32_t *r = (uint32_t *)(uintptr_t)ret[i];
        if (reg[i] < 0 || reg[i] > 28) { badreg++; continue; }   // x29 / x30 are restored by the block's ldp; xzr: nothing to do
        if (r[-1] != 0xD63F03C0u || r[-2] != 0xF94003FDu || r[-3] != 0xF94003DEu || r[-4] != 0x8B1D03DEu || (r[-5] & 0xFFC003FFu) != 0xF94003BDu ||
            (r[-6] & 0x9F00001Fu) != 0x9000001Du || r[0] != 0xA8C17BFDu) { if (shape++ < 4) LOG(RED "[time] %s: gate block at %p is not the rewriter's site_gate shape: kept on the gate", mod, (void *)r); continue; }
        const uint64_t to = (uint64_t)(uintptr_t)(dm_tick_fast + 128 * reg[i]);
        uintptr_t lo = (uintptr_t)(r - 6) & ~(pg - 1), hi = ((uintptr_t)(r - 2) + pg - 1) & ~(pg - 1);
        if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) { if (prot++ < 4) LOG(RED "[time] %s: mprotect %p errno %d: kept on the gate", mod, (void *)lo, errno); continue; }
        r[-6] = 0xD2800000u | (uint32_t)(to & 0xFFFF) << 5 | 30;                 // movz x30, #lo16
        r[-5] = 0xF2A00000u | (uint32_t)((to >> 16) & 0xFFFF) << 5 | 30;         // movk x30, #, lsl #16
        r[-4] = 0xF2C00000u | (uint32_t)((to >> 32) & 0xFFFF) << 5 | 30;         // movk x30, #, lsl #32
        r[-3] = 0xF2E00000u | (uint32_t)((to >> 48) & 0xFFFF) << 5 | 30;         // movk x30, #, lsl #48
        if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[time] %s: mprotect %p back to r-x errno %d", mod, (void *)lo, errno);
        sys_icache_invalidate(r - 6, 16);
        done++;
    }
    LOG("[time] %s: %d of %d counter-read gate blocks read the counter directly (DM_NATIVE_TIME=1)%s; other shape %d, register x29/x30/xzr %d, mprotect failed %d",
        mod, done, n, g_nt_census ? " - census on: the state stays slow, every read is counted at the gate" : "", shape, badreg, prot);
#else
    LOG("[time] %s: %d counter-read gate blocks keep the full gate (DM_NATIVE_TIME needs arm64 Linux)", mod, n);
#endif
}
