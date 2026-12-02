// [ETERNAL route B, pace 26.11] Frame pacing of our own driver (DM_VK_NATIVE=1): the Switch window semantics of the HLE (hle_nvn.c) for
// the native nvnWindowAcquireTexture / nvnQueuePresentTexture of package 2.1 (hle_etr_vkn_frame.c n_acquire / n_present), and the
// statistics the HLE's present feeds (the on-screen counter, perf.txt, dm_perf_present, the presenter's period for DM_FRAME_PACING / ADPF).
#ifndef DM_HLE_ETR_VKN_PACE_H
#define DM_HLE_ETR_VKN_PACE_H
#include <stdint.h>
#include "../gfx/nvn/nvn_obj.h"

int  etr_vkn_pace_install(void);   // etr_vkn_frame_install: DM_VK_NATIVE_PACE (one log line). 0 = ok
int  etr_vkn_pace_level(void);     // DM_VK_NATIVE_PACE as decided: 1 paced, 0 unpaced (statistics still fed)
// n_acquire, the texture index chosen: block (sleep) until the texture may be acquired again (its display slot + one period)
void etr_vkn_pace_acquire(win_t *o, int idx);
// n_present, BEFORE our present: the display slot of this present (the window's pacer), avail[idx], the presenter's period. Returns the slot.
uint64_t etr_vkn_pace_present(win_t *o, int idx);
// n_present, AFTER our present (before dm_nvn_frame_mark): the statistics; shown = the presenter took the image (vkn_mtf_present ok)
void etr_vkn_pace_feed(win_t *o, uint64_t slot, int shown);
void etr_vkn_pace_census(void);    // the 10 s census thread (from etr_vkn_frame_census)
// [fps-limit 3.12] the gear's frame rate limit at DM_VK_NATIVE_PACE=0 (DM_PRESENT_MAX_HZ at install; live: nvn_present_cap_set, any thread).
// etr_vkn_pace_limit_hz: the limit in force on route B (0 = none, or route B not installed, or DM_VK_NATIVE_PACE=1): hle_nvn.c dm_pace_cap_hz,
// perf_android.c's vote.
int  etr_vkn_pace_limit_hz(void);
void nvn_present_cap_set(int hz);

// host tests: a mock clock. now: the pacing clock (ns); wait: block until `at` (returns ns waited); period: the window's period (ns, 0 =
// unpaced), tick = a present moves the adaptive tier on. NULL = the real ones (hle_nvn.c dm_nvn_pace_now / _acquire / _period).
typedef struct {
    uint64_t (*now)(void);
    uint64_t (*wait)(win_t *o, uint64_t at, uint64_t now);
    uint64_t (*period)(const win_t *o, int tick);
    double (*screen_hz)(void);   // [fps-limit 3.12] the screen's refresh (Hz; NULL = the real one: the presenter's / the window's display)
} etr_vkn_pace_ops;
void etr_vkn_pace_test_ops(const etr_vkn_pace_ops *ops);
typedef struct { uint64_t acquires, sleeps, sleep_ns, clamps, presents, paced, misses, resyncs, feeds, iv_disp, iv_cpu, iv_none, gpu; uint64_t period_ns;
                 int limit_hz, lim_held; uint64_t lim_presents, lim_timed, lim_changes, lim_rate_mhz, lim_screen_mhz; } etr_vkn_pace_stats;   // [fps-limit 3.12] lim_*
void etr_vkn_pace_stats_get(etr_vkn_pace_stats *s);
#endif
