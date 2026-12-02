// [ETERNAL route B, owner 26.11: no frame cap, game speed by real time] The game's tick at DM_VK_NATIVE=1 uncapped: the range of the
// engine's own adaptive tick (hle_args.c) and a census of the game speed it gives (docs/NATIVE_PLAN_2026-11-25.md 2.1т «[решение автора
// 26.11: без лимита, скорость по реальному времени]»).
#ifndef DM_HLE_ETR_VKN_TICK_H
#define DM_HLE_ETR_VKN_TICK_H
#include <stdint.h>

// hle_args.c: com_adaptiveTickMinHz / MaxHz for the command line. env_*: getenv of DM_VK_NATIVE, DM_VK_NATIVE_PACE, DM_VK_NATIVE_REALTIME,
// DM_ETERNAL_TICK_MIN, DM_ETERNAL_TICK_MAX (NULL = unset). Returns 1 when the uncapped range was chosen (MaxHz 1000, the PC value), 0 for
// the old one (15..60, clamped to 10..240: DM_VK_NATIVE=0 / 2, DM_VK_NATIVE_PACE=1, DM_VK_NATIVE_REALTIME=0).
int etr_vkn_tick_range(const char *env_native, const char *env_pace, const char *env_rt, const char *env_min, const char *env_max, int *lo, int *hi);
#define ETR_VKN_TICK_MAXHZ_UNCAPPED 1000

// The census (DM_VK_NATIVE=1): install with the main image (checks the build), one call per present (n_present), the 10 s line.
int  etr_vkn_tick_install(const void *main_base, uint64_t main_size);
void etr_vkn_tick_present(void);
void etr_vkn_tick_census(void);
int  etr_vkn_tick_counts(uint64_t *presents, uint64_t *game_frames);   // [Р1 2.12] the hang watch: counts so far (returns 0 when the census is off)
void etr_vkn_tick_test_clock(uint64_t (*now_us)(void));   // host tests: the census's wall clock (NULL = CLOCK_MONOTONIC)

// The estimate itself (pure; host tests). One step per present with what the game holds right then:
//   s_us      the adaptive tick's last call time (us; main+0x68d14a0, written by 0xd3a4a4 once per adaptive game frame)
//   carry_us  its rounding carry before / after (main+0x68d14a8)
//   allow     the tick object's allowHzChange (+0x30): 0 = the frame loop holds the game time manager's hz (one game frame of it per render
//             frame at least; the residual adds catch-up frames when slower)
//   adaptive  com_fixedTic && com_adaptiveTick && ImmediateMode && timescale == 1 (else the loop runs fixed 30 Hz frames)
typedef struct {
    uint64_t prev_s, presents, adaptive, held, fixed;
    int64_t prev_carry;
    double game_us;      // estimated game time advanced
    int hz;              // the game time manager's hz as the last adaptive frame set it (0 = not seen yet)
} etr_vkn_tick_est;
void etr_vkn_tick_est_step(etr_vkn_tick_est *e, uint64_t s_us, int64_t carry_us, int allow, int adaptive, int min_hz, int max_hz);
// the game's arithmetic (0xd3a4a4): us = clamp(d, 1e6 / MaxHz, 1e6 / MinHz) * 0.99996 + carry; hz = ceil(1e6 / us). Returns hz, *frame_us =
// the game time manager's frame (SetGameHz 0x1add2bc: 999960 / hz us).
int etr_vkn_tick_replay(uint64_t d_us, int64_t carry_us, int min_hz, int max_hz, double *frame_us);
#endif
