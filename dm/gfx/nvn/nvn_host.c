// [7.3б 3.12] Host-side pieces of the NVN layer that are not NVN entries, moved out of hle_nvn.c unchanged so that DOOM Eternal builds
// without the HLE NVN (dm/android/CMakeLists.txt DM_WITH_HLE_NVN=OFF) and route B keeps them:
//   - the graphics hold of the pause menu / background / exit (dm_gfx_suspend: hle_hold.c, hle_lifecycle.c; route B's own hold
//     etr_vkn_gfx_suspend -> vkn_mtf_suspend, Р27), with the gate the HLE's submits / presents pass (nvn_gfx_enter / _leave) and the HLE's
//     own drain (nvn_hle_gfx_drain: its translation queue + the translator's GPU work; absent without the HLE NVN);
//   - the serial every NVN object shares (nvn_new_serial: the HLE's objects, route B's _make.c);
//   - the clip-space conventions the game chose (dm_nvn_window_origin / _queue_origin / _depth_mode: set by the HLE's or route B's
//     nvnDeviceSetWindowOriginMode / SetDepthMode / QueueInitialize, read by the translator and route B's census);
//   - [ETERNAL] a guest thread's host stack (nvn_bigstack_*: 1.1 registers each guest thread's own host stack, route B's stack switch
//     (host/hle_etr_vkn_stack.c) and the HLE's big-stack thunk (nvn_entry.S) use it).
#include "../../host/hle.h"
#include <pthread.h>
#include <stdint.h>
#include <sys/mman.h>

// ---------- the clip-space conventions the game chose ----------
// The window origin the game chose (0 = NVN's default LOWER_LEFT, 1 = UPPER_LEFT): the engine's lower-left emulation
// (DM_GFX_TAA_FIX bit 2, built for DOOM 2016, which never sets it) must not run for a game that asks for UPPER_LEFT (Eternal).
int dm_nvn_window_origin = 0;
int dm_nvn_queue_origin = -1;   // [ETERNAL] origin latched at nvnQueueInitialize (-1: no queue yet)
int dm_nvn_depth_mode = -1;   // [ETERNAL route B С4/1 fast28] the depth mode the game chose (1 = NEAR_IS_ZERO; -1 never set): route B's census

uint64_t nvn_new_serial(void) { static _Atomic uint64_t n; return ++n; }

// ---------- 生命周期：dm_gfx_suspend（iOS 进后台前调用；等效 Switch 挂起） ----------
// on=1：之后的提交 / 出图阻塞到 on=0；返回前等正在进行的提交 / 出图调用退出、并等所有在途 GPU 工作完成（iOS 要求后台无 GPU 工作）。
// ---------- Lifecycle: dm_gfx_suspend (called before iOS goes to the background; equivalent to Switch suspend) ----------
// on=1: subsequent submits / presents block until on=0; before returning, wait for in-progress submit / present calls to exit and for all in-flight GPU work to complete (iOS requires no GPU work in the background).
static pthread_mutex_t g_susp_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_susp_cv = PTHREAD_COND_INITIALIZER;
static int g_susp, g_inflight_api;
void nvn_gfx_enter(void) { pthread_mutex_lock(&g_susp_mu); while (g_susp) pthread_cond_wait(&g_susp_cv, &g_susp_mu); g_inflight_api++; pthread_mutex_unlock(&g_susp_mu); }
void nvn_gfx_leave(void) { pthread_mutex_lock(&g_susp_mu); g_inflight_api--; pthread_cond_broadcast(&g_susp_cv); pthread_mutex_unlock(&g_susp_mu); }
// [ETERNAL Р27 3.12] route B (DM_VK_NATIVE=1) submits and presents through its own entries (hle_etr_vkn_frame.c), never through nvn_gfx_enter
// above, and has no translator queue: x_drain / mtl_drain are a no-op there ("mtl_drain reached the translator's door", red) and nothing
// stopped its frame. etr_vkn_gfx_suspend (weak; 1 = route B held / released it: its presents wait, its GPU-waited gates are opened, its
// submits drained - vkn_mtf_suspend) takes the translator's place; DM_VK_NATIVE_HOLD=0 = as before.
// [7.3б] nvn_hle_gfx_drain (weak, hle_nvn.c): the HLE's translation queue and the translator's in-flight GPU work (x_drain + mtl_drain);
// a build without the HLE NVN has neither.
int etr_vkn_gfx_suspend(int on) __attribute__((weak));
void nvn_hle_gfx_drain(void) __attribute__((weak));
void dm_gfx_suspend(int on) {
    pthread_mutex_lock(&g_susp_mu);
    g_susp = on != 0;
    if (on) while (g_inflight_api) pthread_cond_wait(&g_susp_cv, &g_susp_mu);
    else pthread_cond_broadcast(&g_susp_cv);
    pthread_mutex_unlock(&g_susp_mu);
    if (etr_vkn_gfx_suspend && etr_vkn_gfx_suspend(on)) { if (on) LOG("[nvn] 图形挂起：在途 GPU 工作已清空（路径 B）"); else LOG("[nvn] 图形恢复（路径 B）"); return; }
    if (on) { if (nvn_hle_gfx_drain) nvn_hle_gfx_drain(); LOG("[nvn] 图形挂起：在途 GPU 工作已清空%s", nvn_hle_gfx_drain ? "" : "（no HLE NVN in this build: nothing of it to drain）"); } else LOG("[nvn] 图形恢复");
}

#ifdef DM_GAME_ETERNAL
// ---------- a guest thread's host stack ----------
// The HLE's big-stack thunk (nvn_entry.S nvn_bigstack_entry, DM_VK_NATIVE_DIRECT=0) and route B's stack switch (host/hle_etr_vkn_stack.c)
// run a driver-deep call on a 1 MiB host stack of the calling thread (made on its first use, a guard page below).
static __thread uint8_t *t_big;
#define NVN_BIGSTACK (1u << 20)
// [1.1 27.11] DM_VK_NATIVE_DIRECT=1 (host/hle_etr_vkn_direct.c): a guest thread runs on its own host stack (its pthread stack, the game's
// stack + 1 MiB) and registers it here: sp on it = "on the host stack already" (the wrappers left run in place, no mmap).
static __thread uintptr_t t_own_lo, t_own_hi;
void nvn_bigstack_adopt(uintptr_t lo, uintptr_t hi) { t_own_lo = lo; t_own_hi = hi; }
int nvn_bigstack_owned(void) { return t_own_hi != 0; }   // [1.1b 27.11] the census of the switches (host/hle_etr_vkn_stack.c)
int nvn_bigstack_on(uintptr_t sp) { return (t_own_hi && sp > t_own_lo && sp <= t_own_hi) || (t_big && sp >= (uintptr_t)t_big && sp <= (uintptr_t)t_big + NVN_BIGSTACK); }
void *nvn_bigstack_top(uintptr_t sp) {   // the top of this thread's 1 MiB host stack, or NULL when sp already runs on it
    if (t_own_hi && sp > t_own_lo && sp <= t_own_hi) return NULL;   // [1.1] (sp 0, the self-test's "make one", never matches)
    if (!t_big) {
        uint8_t *m = mmap(NULL, NVN_BIGSTACK + 0x4000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (m == MAP_FAILED) die("NVN big stack mmap");
        mprotect(m, 0x4000, PROT_NONE);   // guard page below the stack
        t_big = m + 0x4000;
    }
    if (sp >= (uintptr_t)t_big && sp <= (uintptr_t)t_big + NVN_BIGSTACK) return NULL;
    return t_big + NVN_BIGSTACK;
}
#endif
