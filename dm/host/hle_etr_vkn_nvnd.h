// [ETERNAL route B 7.3 3.12] NVN directly (docs/NATIVE_ROADMAP_2026-11-27.md step 7.3; owner 3.12: "ideally replace the whole NVN with
// native"): route B's own NVN loader, the command memory left alone, and the census of what route B still calls in the HLE NVN code
// (gfx/nvn/hle_nvn.c) - per frame and outside frames. DM_VK_NATIVE=1 only; at 0 / 2 nothing of this runs.
// Switches (read once in etr_vkn_boot, before any guest thread):
//   DM_VK_NATIVE_NVNDIRECT  a mask, default 3 (all); 0 = as before 7.3
//     1 LOADER  the game's NVN loader (nvnBootstrapLoader -> nvnDeviceGetProcAddress, 525 names asked twice = 1050 calls through the HLE's
//               counting thunk until 7.3) is answered by route B: nvnDeviceGetProcAddress is our function, each of the 180 entries main calls
//               gets our native function straight from route B's table (hle_etr_vkn.c etr_vkn_own_resolve: the same function, alongside
//               wrappers included, the HLE's slot table not involved), the names main never calls get the HLE's thunk while the HLE is
//               linked (dm_nvn_lookup_hle: today's answer, counted and red if ever called), else a red counted stub of ours. Needs
//               DM_VK_NATIVE_DIRECT=1 (the threads on their own host stacks) and DM_VK_NATIVE_NONVN bit 2 (our fallbacks); under
//               DM_NVN_COUNT / _PROF / _TRACE and DM_VK_NATIVE_NVNCEN the HLE answers (its thunks count / time / trace).
//     2 CMDMEM  nothing is written into the game's command memory (hle_etr_vkn_nonvn.c nv_begin / nv_end): the handle of a recording is a
//               number of ours; the engine reads a command buffer back only through IsRecording.
//   DM_VK_NATIVE_NVNCEN     0 (default) / 1: the per-entry census (a diagnostic): sets DM_NVN_PROF=1 (the HLE's timing wrapper on every
//               entry, our natives inside it; LOADER off), the 10 s line lists the entries by calls and by time a frame and what the load
//               before the first frame called; the present-service doors are timed.
// Census line (10 s, when it changed): "[vkn] NVN (7.3): ..." (hle_etr_vkn_nvnd.c etr_vkn_nvnd_census).
#ifndef DM_HLE_ETR_VKN_NVND_H
#define DM_HLE_ETR_VKN_NVND_H
#include <stdint.h>

enum { ETR_ND_LOADER = 1, ETR_ND_CMDMEM = 2, ETR_ND_ALL = 3 };
// the doors of route B into the HLE NVN code (gfx/nvn/hle_nvn.c), counted where route B calls them
enum {
    ETR_NU_FRAME_MARK,    // hle_etr_vkn_frame.c n_present -> dm_nvn_frame_mark (frame counter, [nvn] 帧 line, DM_DETCLOCK tick)     a frame
    ETR_NU_PRESENT_FEED,  // hle_etr_vkn_pace.c -> dm_nvn_present_feed (on-screen counter, perf.txt, timing lines)                   a frame
    ETR_NU_CPU_FEED,      // hle_etr_vkn_pace.c -> dm_frame_cpu_feed (the counter's C column)                                      a frame
    ETR_NU_PACE_NOW,      // hle_etr_vkn_pace.c -> dm_nvn_pace_now (DM_VK_NATIVE_PACE=1 only)
    ETR_NU_PACE_WAIT,     // hle_etr_vkn_pace.c -> dm_nvn_pace_acquire (DM_VK_NATIVE_PACE=1 only)
    ETR_NU_PACE_PERIOD,   // hle_etr_vkn_pace.c -> dm_nvn_pace_period (DM_VK_NATIVE_PACE=1 only)
    ETR_NU_SPARSE_POOL,   // hle_etr_vkn_make.c -> nvn_sparse_pool (virtual / physical pool init / finalize: host memory)
    ETR_NU_VPOOL_HOST,    // hle_etr_vkn_make.c -> nvn_vpool_host (a virtual pool's host range)
    ETR_NU_MAPV,          // hle_etr_vkn_nonvn.c -> nvn_sparse_mapv (MapVirtual)
    ETR_NU_PHYS_DMABUF,   // hle_etr_vkn_make.c / _pool.c -> nvn_phys_pool_dmabuf
    ETR_NU_PHYS_USERS,    // hle_etr_vkn_tex.c -> nvn_sparse_phys_users
    ETR_NU_SERIAL,        // hle_etr_vkn_make.c -> nvn_new_serial (every object created)
    ETR_NU_BIGSTACK,      // hle_etr_vkn_stack.c -> nvn_bigstack_top (a call off a host stack)
    ETR_NU_N
};
int etr_vkn_nvnd_boot(int mode);   // hle_etr_vkn.c etr_vkn_boot, before etr_vkn_direct_boot (NVNCEN sets DM_NVN_PROF); the mask
int etr_vkn_nvnd_mask(void);       // the mask as set (0 when not mode 1); the loader bit only once etr_vkn_nvnd_install kept it
void etr_vkn_nvnd_install(void);   // hle_etr_vkn.c etr_vkn_after_load, after the natives' installs: decides the loader
// gfx/nvn/hle_nvn.c nvn_lookup (and the import nvnBootstrapLoader when the HLE is not built): the function the game gets for `name`;
// NULL = route B's loader is off (the HLE answers)
void *etr_vkn_nvnd_lookup(const char *name);
void etr_vkn_nvnd_census(void);    // the 10 s census thread (mode 1)
// the counters (tests and the census)
typedef struct {
    uint64_t asked, ours, getproc, to_hle, stubs, unknown, stub_calls;   // the loader: names asked, answers by kind, stub calls (red)
    uint64_t door[ETR_NU_N], door_ns[ETR_NU_N];                          // the doors (door_ns: NVNCEN only)
    uint64_t tokens;                                                     // recordings named by a number of ours (CMDMEM)
} etr_vkn_nvnd_stats;
void etr_vkn_nvnd_stats_get(etr_vkn_nvnd_stats *s);
// for the callers of the doors (weak: a test link without hle_etr_vkn_nvnd.c counts nothing)
void etr_vkn_nu_hit(int k) __attribute__((weak));
int etr_vkn_nu_timing(void) __attribute__((weak));
void etr_vkn_nu_time(int k, uint64_t ns) __attribute__((weak));
#define ETR_NU(k) do { if (etr_vkn_nu_hit) etr_vkn_nu_hit(k); } while (0)
#define ETR_NU_E(k) (etr_vkn_nu_hit ? etr_vkn_nu_hit(k) : (void)0)   // (the same as an expression)
#include <time.h>
static inline uint64_t etr_vkn_nu_clock(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }   // the timed doors
#define ETR_NU_TIMED(k, stmt) do { const uint64_t nu_t0_ = etr_vkn_nu_timing && etr_vkn_nu_timing() ? etr_vkn_nu_clock() : 0; stmt; \
                                   if (etr_vkn_nu_hit) { etr_vkn_nu_hit(k); } \
                                   if (nu_t0_ && etr_vkn_nu_time) { etr_vkn_nu_time(k, etr_vkn_nu_clock() - nu_t0_); } } while (0)
#endif
