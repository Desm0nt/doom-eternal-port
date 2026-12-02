// [ETERNAL 6.3, 3.12] DM_NATIVE_TIME: the guest's system-counter reads without the full gate (hle_ntime.c).
#pragma once
#include <stdint.h>
#include <stdatomic.h>

// The state the rewritten gate blocks read (entry.S dm_tick_fast): [0] = the guest tick offset, or DM_TICK_SLOW set = take the full gate
// (frozen clock, pause hold, DM_DETCLOCK, census, before the clock is set up); [1] = the multiplier 19.2 MHz / CNTFRQ in 32.32 fixed point.
#define DM_TICK_SLOW (UINT64_C(1) << 63)
extern _Atomic uint64_t dm_tick_state[2];

int dm_ntime_on(void);                    // DM_NATIVE_TIME as resolved once (1 = the guest clock counts in counter ticks, the blocks read it directly)
uint64_t dm_ntime_raw(void);              // the host counter scaled to 19.2 MHz ticks (CNTVCT x multiplier >> 32; tests: CLOCK_MONOTONIC)
uint64_t dm_ntime_tick_to_ns(uint64_t t); // 19.2 MHz ticks -> ns (x 625 / 12)
uint64_t dm_ntime_ns_to_tick(uint64_t ns);
void dm_ntime_publish(uint64_t lag, int slow);   // hle_os.c, under its freeze lock: the offset the blocks subtract, or "slow"
int dm_ntime_census_on(void);             // DM_TIME_CENSUS=1: every read goes through the gate and is counted
void dm_ntime_count_gate(unsigned slot, uint64_t ret, uint64_t orig);   // hle.c gate_dispatch (census only)
void dm_ntime_count_svc(void);            // hle_svc.c svc 0x1E GetSystemTick (census only)
