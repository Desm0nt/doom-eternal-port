// 出图节拍器（纯函数，Mac / iOS 共用；单测 tests/t_pace.c）。
// 语义同垂直同步：节拍点 = 上一节拍点 + 周期。早到 → 等到节拍点；迟到不足一个周期 → 立即出图、保持原相位；
// 落后一个周期以上（卡顿）→ 从当前时刻重新起拍，不连发追帧。周期 0 = 不等（节拍点跟随当前时刻）。
// Present pacer (pure function, shared by Mac / iOS; unit test tests/t_pace.c).
// Semantics as vsync: present slot = previous present slot + period. Early → wait until the present slot; late by less than one period → present immediately and keep the original phase;
// behind by one period or more (stutter) → restart the cadence from the current time, no burst of presents to catch up. Period 0 = no wait (the present slot follows the current time).
#pragma once
#include <stdint.h>

typedef struct { uint64_t target; } nvn_pacer;

// now：单调时钟（ns）；period：本帧周期（ns，0 = 不等）。返回需要等待的 ns（0 = 立即出图），并更新内部目标时刻。
// now: monotonic clock (ns); period: this frame's period (ns, 0 = no wait). Returns the ns to wait (0 = present immediately) and updates the internal target time.
static inline uint64_t nvn_pace(nvn_pacer *p, uint64_t now, uint64_t period) {
    if (!period || !p->target) { p->target = now; return 0; }
    uint64_t next = p->target + period;
    if (now <= next) { p->target = next; return next - now; }
    p->target = now - next < period ? next : now;
    return 0;
}

// 出图帧率 = 屏幕刷新率的整数分之一里不低于目标（60，省电模式 30）的最小一档：每帧在屏上停整数个刷新周期，没有交替抖动。
// 60 / 120 Hz 屏 → 60；144 → 72；165 → 82.5；100 → 100；240 → 60；省电 30：120 → 30、144 → 36。刷新率读不到（0）就按目标。
// 0.02 的余量让 119.88 / 59.94 这类 NTSC 档按 2 / 1 倍算
// Present frame rate = the smallest tier among integer fractions of the screen refresh rate that is not below the target (60, power saving mode 30): each frame stays on screen for an integer number of refresh cycles, with no alternating jitter.
// 60 / 120 Hz screen → 60; 144 → 72; 165 → 82.5; 100 → 100; 240 → 60; power saving 30: 120 → 30, 144 → 36. When the refresh rate cannot be read (0), the target is used.
// The 0.02 margin lets NTSC rates like 119.88 / 59.94 count as 2 / 1 times
static inline double nvn_pace_hz(double screen_hz, double floor_hz) {
    if (screen_hz <= 0 || floor_hz <= 0) return floor_hz;
    double k = (double)(long)(screen_hz / floor_hz + 0.02); return k >= 1 ? screen_hz / k : screen_hz;
}

// [ETERNAL route B, pace 26.11] The window's Switch semantics as pure steps, shared by the HLE (hle_nvn.c nvnQueuePresentTexture /
// nvnWindowAcquireTexture, DM_VK_NATIVE=0) and our own driver (host/hle_etr_vkn_pace.c, DM_VK_NATIVE=1): a present only enqueues, its
// display slot is the pacer's (nvn_pace), and its texture can be acquired again at slot + one period (avail[idx]; 0 = at once).
// Returns the slot (ns, the caller's clock). pace / avail: win_t.pace / win_t.avail.
static inline uint64_t nvn_pace_present(uint64_t *pace, uint64_t avail[4], int idx, uint64_t now, uint64_t period) {
    nvn_pacer pc = {*pace};
    const uint64_t slot = now + nvn_pace(&pc, now, period);
    *pace = pc.target;
    if (idx >= 0 && idx < 4) avail[idx] = period ? slot + period : 0;
    return slot;
}
// The acquire of texture idx: when it may be handed out (0 = at once) and how long the caller has to wait from now (ns).
static inline uint64_t nvn_pace_avail(const uint64_t avail[4], int idx) { return idx >= 0 && idx < 4 ? avail[idx] : 0; }
static inline uint64_t nvn_pace_wait_ns(uint64_t at, uint64_t now) { return at > now ? at - now : 0; }

// [ETERNAL fps-limit 3.12] The gear's frame rate limit on route B (owner 3.12: «no limit / 30 / 45 / 60 / 90», default no limit as decided
// 26.11; DM_PRESENT_MAX_HZ at the start, PaceVote.setCap live; host/hle_etr_vkn_pace.c). The present rate for a limit on this screen:
//   limit <= 0                     -> 0 (no limit)
//   screen unknown (<= 0)          -> the limit
//   a whole fraction of the screen within 2 % of the limit -> that fraction, exactly the panel's (every frame the same number of refreshes:
//                                     30 / 60 on 120 Hz, 45 / 90 on 90 Hz, 30 on 60 Hz; 59.94 / 119.88 panels count too)
//   the limit at or above the screen (2 % margin) -> the screen (one frame a refresh: 90 on a 60 Hz screen)
//   else (45 / 90 on a 120 Hz screen: the 90 Hz mode not granted yet / refused): uneven = 0 -> the largest whole fraction of the screen below
//     the limit (45 -> 40, 90 -> 60 on 120 Hz: even, and the counter shows that rate); uneven = 1 (DM_PRESENT_UNEVEN=1) -> the limit itself
//     (45 on 120 Hz: frames held 3-3-2 refreshes = 25 / 25 / 16.7 ms).
// The 45 numbers (owner's question 3.12): on a 90 Hz mode every frame is 2 refreshes = 22.2 ms (spread 0); on 120 Hz the limit itself is
// 25 / 25 / 16.7 ms (mean 22.2, spread 3.9 ms, max - min 8.3 ms); the even fallback 40 is 25 ms flat. Hence the 90 Hz mode first
// (nvn_pace_limit_vote_hz + PaceVote's mode request), the even fallback while the panel is not there.
static inline double nvn_pace_limit_hz(double screen_hz, int limit, int uneven) {
    if (limit <= 0) return 0;
    if (screen_hz <= 0) return limit;
    long k = (long)(screen_hz / limit + 0.5); if (k < 1) k = 1;
    const double even = screen_hz / (double)k, d = even > limit ? even - limit : limit - even;
    if (d <= limit * 0.02) return even;
    if (limit >= screen_hz * 0.98) return screen_hz;
    if (uneven) return limit;
    const double r = screen_hz / limit - 0.02; long j = (long)r; if (j < r) j++; if (j < 1) j = 1;   // nvn_pace_cap_hz's rule (DOOM 2016)
    return screen_hz / (double)j;
}
// The display rate the window votes for a route B limit (android/perf_android.c vote_for; PaceVote.java asks the window for that mode): a
// limit that is a whole fraction of the marker vote (120: 60, 40, 30, 24...) keeps base (the pace-vote rule: 30 -> 60 Hz, 60 -> 120); any
// other limit (45, 90 on a 120 marker) votes the lowest of the display's modes (not above the marker) at a whole multiple of it (within
// 1 Hz: 90 Hz for both 45 and 90, as frontend-common GearDisplay.modeFor picks); no such mode, or no mode list yet -> base.
static inline float nvn_pace_limit_vote_hz(int limit, const float *modes, int n, float marker, float base) {
    if (limit <= 0 || !(marker > 0)) return base;
    long k = (long)(marker / limit + 0.5); if (k < 1) k = 1;
    const double f = marker / (double)k, d = f > limit ? f - limit : limit - f;
    if (d <= limit * 0.02) return base;
    float best = 0;
    for (int i = 0; modes && i < n; i++) {
        const float r = modes[i];
        if (!(r > 0) || r > marker + 1.0f) continue;
        const long m = (long)(r / limit + 0.5); const double e = r > m * (double)limit ? r - m * (double)limit : m * (double)limit - r;
        if (m < 1 || e > 1.0) continue;
        if (best == 0 || r < best) best = r;
    }
    return best > 0 ? best : base;
}
