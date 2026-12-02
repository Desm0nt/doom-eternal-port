// [ETERNAL route B, Р1 2.12] The hang watch (DM_HANG_WATCH, default 1): a host thread that notices "the game stopped reacting while the
// screen keeps going" and writes, once, what every guest thread is doing (hle_hangwatch.c, report body in hle_thread.c
// dm_thread_hang_report). The decision is a pure step function so the host tests can drive it with made-up observations.
#ifndef DM_HLE_HANGWATCH_H
#define DM_HLE_HANGWATCH_H
#include <stddef.h>
#include <stdint.h>

// One look at the game (every 250 ms). Times are CLOCK_MONOTONIC ns.
typedef struct {
    uint64_t now;
    int have_frames;                  // the tick census runs (hle_etr_vkn_tick.c): presents / frames are valid
    uint64_t presents, frames;        // presents and game frames counted so far
    uint32_t n_launch, n_map, n_load; // anchors so far (hle_eternal_ui.c): LaunchLoadScreen, "Map loaded in", LevelLoadCompleted
    uint64_t t_map;                   // time of the newest map anchor (0 = none)
    uint64_t edges, edge_ns;          // button press edges handed to the game (hle_hid.c fill), the newest one's time
    int request;                      // the request file <runtime>/hangwatch.req was there
} hw_obs;

enum { HW_NONE, HW_LOADSCREEN, HW_FREEZE, HW_REQUEST };

typedef struct {
    // settings (dm_hangwatch_init_state)
    uint64_t thr_ns, gap_ns; int max_auto, max_req;
    // state
    int init, nauto, nreq;
    uint64_t presents, presents_ns, frames, frames_ns, frames_at_load, edges, edge_after_map, freeze_edge, last_ns, fired_frames;
    uint32_t load_seen, map_seen, fired_map;
} hw_state;

void dm_hangwatch_init_state(hw_state *s, double thr_s, int max_auto);
// One step. Returns HW_* (HW_NONE = nothing to report) and, for a report, the reason in why[n]:
//   HW_LOADSCREEN  a level is loaded (map #N) but LevelLoadCompleted #N has not come, and a button press made after map #N got no
//                  reaction for thr seconds while the screen kept presenting (R1: the "Press A" screen that does not take A)
//   HW_FREEZE      in a level (game frames ran after the newest load), game frames stopped for thr seconds while presents went on, no
//                  load is in progress, and a press made during the stop went unanswered for thr / 2 (one report per stop)
//   HW_REQUEST     the request file (a test script: adb shell touch .../dm/hangwatch.req), up to 20 per process
// Automatic reports: at most max_auto per process, gap_ns apart.
int dm_hangwatch_step(hw_state *s, const hw_obs *o, char *why, size_t n);

// Start the watch thread (once; DM_HANG_WATCH=0: nothing). hle_etr_vkn_frame.c calls it at install.
void dm_hangwatch_start(void);
// Write one report now (the watch thread; the host tests). Returns 0 when it was written to <runtime>/hangwatch.txt.
int dm_hangwatch_report(int kind, const char *why, const hw_obs *o);
#endif
