// [ETERNAL 6.3, 3.12] Host test of the guest clock with DM_NATIVE_TIME (hle_os.c + hle_ntime.c): WSL gcc, plain / ASan + UBSan / TSan.
// The arm64 block + routine is checked separately in an emulator (ntime_fast_emu.py); here "a fast read" is the routine's formula in C:
// state word clear -> dm_ntime_raw() - offset, else the gate (dm_guest_tick()). On x86 the counter is CLOCK_MONOTONIC as a 1 GHz counter.
// Run: etr_ntime_test.sh (modes: 1 = DM_NATIVE_TIME=1, 0 = DM_NATIVE_TIME=0, c = DM_NATIVE_TIME=1 + DM_TIME_CENSUS=1)
#include "hle.h"
#include "hle_ntime.h"
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

// what hle_os.c / hle_ntime.c link against in the full build
void crash_watch_frame(void) {}
void dm_doom_tick_diag(void) {}
void dm_guest_clock_advanced(void) {}
void uimsg_subscribe(void (*f)(const char *, const char *, const char *)) { (void)f; }
module_t *module_of(const void *p) { (void)p; return NULL; }
uint32_t arc4random(void) { return 4; }
void arc4random_buf(void *p, size_t n) { memset(p, 4, n); }

static void nap_ms(int ms) { struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L}; nanosleep(&ts, 0); }
static uint64_t read_any(int fast) {   // one guest counter read: as the rewritten block would (fast = 1) or through the gate
    while (fast) {   // entry.S dm_tick_fast: state, counter, state again (retry if it changed)
        const uint64_t st = atomic_load_explicit(&dm_tick_state[0], memory_order_acquire); if (st & DM_TICK_SLOW) break;
        const uint64_t r = dm_ntime_raw(); if (atomic_load_explicit(&dm_tick_state[0], memory_order_acquire) != st) continue;
        return r - st;
    }
    guest_clock_read_wait(); return dm_guest_tick();
}
static int is_slow(void) { return (atomic_load(&dm_tick_state[0]) & DM_TICK_SLOW) != 0; }

static void *hold_reader(void *arg) { (void)arg; uint64_t t = read_any(1); return (void *)(uintptr_t)(t ? 1 : 2); }
static _Atomic int g_stop; static _Atomic uint64_t g_back, g_back_max, g_reads;
static void *spin_reader(void *arg) {
    uint64_t last = 0; int k = (int)(uintptr_t)arg;
    while (!atomic_load(&g_stop)) {
        const uint64_t t = read_any((k + (int)atomic_load(&g_reads)) & 1);
        if (t < last) { atomic_fetch_add(&g_back, 1); uint64_t d = last - t, m = atomic_load(&g_back_max); while (d > m && !atomic_compare_exchange_weak(&g_back_max, &m, d)) {} }
        last = t; atomic_fetch_add(&g_reads, 1);
    }
    return NULL;
}

int main(int argc, char **argv) {
    const char mode = argc > 1 ? argv[1][0] : '1';
    setenv("DM_NATIVE_TIME", mode == '0' ? "0" : "1", 1);
    if (mode == 'c') setenv("DM_TIME_CENSUS", "1", 1); else unsetenv("DM_TIME_CENSUS");
    unsetenv("DM_DETCLOCK");
    (void)dm_ntime_on(); (void)guest_ns();   // set up (its log line) before the start is compared
    const uint64_t n0 = now_ns(), g0 = guest_ns();
    CHECK(dm_ntime_on() == (mode != '0'), "DM_NATIVE_TIME resolved %d", dm_ntime_on());
    CHECK(g0 + 2000000 > n0 && g0 < n0 + 2000000, "the clock starts at now_ns: guest %llu now %llu", (unsigned long long)g0, (unsigned long long)n0);
    // 1. the state: fast only with native time and no census; the block's formula = the gate's value
    CHECK(is_slow() == (mode != '1'), "state slow %d in mode %c", is_slow(), mode);
    for (int i = 0; i < 1000; i++) {
        const uint64_t a = read_any(1), b = read_any(0), c = read_any(1);
        CHECK(a <= b && b <= c, "fast / gate / fast not in order: %llu %llu %llu", (unsigned long long)a, (unsigned long long)b, (unsigned long long)c);
        if (c - a > 19200 * 50) { CHECK(0, "reads 50 ms apart: %llu", (unsigned long long)(c - a)); break; }
    }
    { const uint64_t t = dm_guest_tick(), ns = guest_ns(), t2 = dm_guest_tick();
      CHECK(ns * 12 / 625 + 1 >= t && ns * 12 / 625 <= t2 + 1, "guest_ns %llu and guest_tick %llu..%llu disagree", (unsigned long long)ns, (unsigned long long)t, (unsigned long long)t2); }
    // 2. a freeze: the blocks take the gate, the value stands; thawed: the clock goes on from the frozen value, no jump
    const uint64_t before = read_any(1);
    guest_clock_freeze_for(1, 1);
    CHECK(is_slow(), "frozen but the state is fast");
    const uint64_t f1 = read_any(1); nap_ms(30); const uint64_t f2 = read_any(1), fns = guest_ns();
    CHECK(f1 == f2 && f1 >= before, "frozen clock moved: %llu -> %llu (before %llu)", (unsigned long long)f1, (unsigned long long)f2, (unsigned long long)before);
    guest_clock_freeze_for(2, 1); guest_clock_freeze_for(1, 0);
    CHECK(is_slow() && read_any(1) == f1, "one of two reasons lifted: must stay frozen");
    guest_clock_freeze_for(2, 0);
    CHECK(is_slow() == (mode != '1'), "thawed: state slow %d in mode %c", is_slow(), mode);
    const uint64_t a1 = read_any(1);
    CHECK(a1 >= f1 && a1 - f1 < 19200 * 5, "thaw jumped: frozen %llu, after %llu (%.3f ms)", (unsigned long long)f1, (unsigned long long)a1, (a1 - f1) / 19200.0);
    nap_ms(20); const uint64_t a2 = read_any(1);
    CHECK(a2 - a1 >= 19200 * 15 && a2 - a1 < 19200 * 200, "after the thaw 20 ms read as %.3f ms", (a2 - a1) / 19200.0);
    CHECK(fns + 2000 >= f1 * 625 / 12 && fns <= f1 * 625 / 12 + 2000, "frozen guest_ns %llu vs frozen tick %llu", (unsigned long long)fns, (unsigned long long)f1);
    // 3. the pause hold (reason 3): a guest read waits until the hold ends, then sees the clock go on
    guest_clock_freeze_for(3, 1);
    pthread_t th; pthread_create(&th, NULL, hold_reader, NULL);
    nap_ms(40);
    guest_clock_freeze_for(3, 0);
    void *r = NULL; pthread_join(th, &r);
    CHECK(r == (void *)1, "the held reader returned %p", r);
    // 4. readers on 4 threads, half of the reads fast, while freezes come and go: per thread the clock never steps back by more than a
    //    read's own latency (the race a freeze always had: a read that started before it can finish after it, as with the old gate)
    pthread_t rd[4]; for (int i = 0; i < 4; i++) pthread_create(&rd[i], NULL, spin_reader, (void *)(uintptr_t)i);
    for (int i = 0; i < 200; i++) { guest_clock_freeze_for(1, 1); nap_ms(1); guest_clock_freeze_for(1, 0); nap_ms(1); }
    atomic_store(&g_stop, 1); for (int i = 0; i < 4; i++) pthread_join(rd[i], NULL);
    CHECK(atomic_load(&g_back_max) < 19200 * 2, "a thread saw the clock go back %.3f ms (%llu times in %llu reads)", atomic_load(&g_back_max) / 19200.0,
          (unsigned long long)atomic_load(&g_back), (unsigned long long)atomic_load(&g_reads));
    fprintf(stderr, "[test] mode %c: %llu reads on 4 threads over 200 freezes, back steps %llu (max %.1f us)\n", mode, (unsigned long long)atomic_load(&g_reads),
            (unsigned long long)atomic_load(&g_back), atomic_load(&g_back_max) / 19.2);
    // 5. the frozen total equals the lag: guest time behind wall time by about the frozen spans
    const uint64_t wall = now_ns() - n0, guest = guest_ns() - g0;
    CHECK(guest < wall && wall - guest > 30000000ull, "frozen spans not taken off: wall %.1f ms guest %.1f ms", wall / 1e6, guest / 1e6);
    // 6. scaling: 19.2 MHz ticks <-> ns round trip
    CHECK(dm_ntime_tick_to_ns(19200000) == 1000000000ull && dm_ntime_ns_to_tick(1000000000ull) == 19200000, "tick / ns scale");
    if (mode == 'c') { dm_ntime_count_gate(5, 0x1000, 0x340a70); dm_ntime_count_svc(); CHECK(is_slow(), "census keeps the gate"); }
    fprintf(stderr, "[test] etr_ntime_test mode %c: %s (%d failures)\n", mode, fails ? "FAIL" : "PASS", fails);
    return fails != 0;
}
