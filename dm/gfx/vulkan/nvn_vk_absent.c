// [ETERNAL 7.4 3.12] A build without the NVN -> Vulkan translator (dm/android/CMakeLists.txt DM_WITH_TRANSLATOR=OFF, the default for
// eternal; owner 3.12: "ideally replace the whole NVN with native"). The adapter nvn_vk.c (the HLE's mtl_* doors) runs as the null
// backend there: dm_vk_initialize never initialises the translator, g_null / g_nonvn are 1 from the start, and every door below is
// guarded by them (a door that is still reached is counted and named red by route B's no-NVN census, hle_etr_vkn_nonvn.c). These are
// the translator's entry points the adapter's source still names; they answer without it and are never reached. A call that does reach
// one is a bug of the build (an old-path caller not behind the null backend): it is logged red once per entry and does nothing.
// The list is the adapter's whole remaining dependency on the translator (docs/NATIVE_ROADMAP_2026-11-27.md 7.4, the dependency map).
#ifdef DM_NO_TRANSLATOR
#include "../../host/dm.h"
#include "../nvn/nvn_obj.h"
#include "engine/xbg_game_internal.h"
#include <stdatomic.h>

#define ABSENT_RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
static _Atomic uint32_t g_absent_calls;
static void absent(const char *what) {
    if (atomic_fetch_add(&g_absent_calls, 1) < 16)
        LOG(ABSENT_RED "[vk] %s: the translator is not in this build (DM_WITH_TRANSLATOR=OFF); the call does nothing", what);
}
// The calls into the absent translator since start (a census may print it; 0 expected).
uint32_t dm_vk_absent_calls(void);
uint32_t dm_vk_absent_calls(void) { return atomic_load(&g_absent_calls); }

int xbg_game_initialize(const xbg_game_config *config, char *error, size_t error_bytes) {
    (void)config; absent("xbg_game_initialize");
    if (error && error_bytes) snprintf(error, error_bytes, "the NVN translator is not in this build (route B only)");
    return -1;
}
int xbg_game_shutdown(void) { return 0; }
int xbg_game_set_sampler_mirror_clamp_to_edge(VkBool32 enabled) { (void)enabled; absent("xbg_game_set_sampler_mirror_clamp_to_edge"); return -1; }
int xbg_game_set_sampler_filter_minmax(VkBool32 enabled) { (void)enabled; absent("xbg_game_set_sampler_filter_minmax"); return -1; }
void xbg_wtrack_use_host_hooks(void) { absent("xbg_wtrack_use_host_hooks"); }
int xbg_wtrack_fault(void *addr) { (void)addr; return 0; }   // (a fault hook: never installed without the translator; 0 = not ours)
void xbg_wtrack_prepare(void *addr, size_t len) { (void)addr; (void)len; }
int xbg_evguard_fault(void *addr, int is_write, void *uc);
int xbg_evguard_fault(void *addr, int is_write, void *uc) { (void)addr; (void)is_write; (void)uc; return 0; }
void xbg_legacy_pool_add(void *memory, size_t bytes) { (void)memory; (void)bytes; absent("xbg_legacy_pool_add"); }
void xbg_legacy_pool_del(void *memory) { (void)memory; absent("xbg_legacy_pool_del"); }
void xbg_game_event_read(const void *addr) { (void)addr; absent("xbg_game_event_read"); }
void xbg_submit(int count, const uint64_t *handles) { (void)count; (void)handles; absent("xbg_submit"); }
uint64_t xbg_legacy_last_fence(void) { absent("xbg_legacy_last_fence"); return 0; }
int xbg_legacy_wait(uint64_t fence, uint64_t timeout) { (void)fence; (void)timeout; absent("xbg_legacy_wait"); return 1; }
void xbg_legacy_finish(void) { absent("xbg_legacy_finish"); }
void xbg_legacy_register_texture(int id, const tex_t *t, const view_t *v) { (void)id; (void)t; (void)v; absent("xbg_legacy_register_texture"); }
void xbg_legacy_register_sampler(int id, const samp_par *s) { (void)id; (void)s; absent("xbg_legacy_register_sampler"); }
void xbg_legacy_prog_release(prog_t *program) { (void)program; absent("xbg_legacy_prog_release"); }
void xbg_legacy_tex_release(tex_t *texture) { (void)texture; absent("xbg_legacy_tex_release"); }
void xbg_legacy_read_texels(const tex_t *texture, unsigned level, unsigned layer, const NVNcopyRegion *region, uint8_t *dst, size_t row, size_t image) {
    (void)texture; (void)level; (void)layer; (void)region; (void)dst; (void)row; (void)image; absent("xbg_legacy_read_texels");
}
void xbg_present_texture(const win_t *window, const tex_t *texture) { (void)window; (void)texture; absent("xbg_present_texture"); }
void xbg_game_set_frame(uint64_t frame) { (void)frame; absent("xbg_game_set_frame"); }
double xbg_game_gpu_ms(uint64_t frame) { (void)frame; return -1; }
void xbg_game_get_stats(xbg_game_stats *out) { if (out) memset(out, 0, sizeof *out); }
void xbg_game_frame_counters(xbg_frame_counters *out) { if (out) memset(out, 0, sizeof *out); }
// gfx/nvn/hle_nvn.c nvnMemoryPoolInitialize / Finalize: the translator's zero-copy chunks over a pool's memory (xbg_game.cpp namespace zc,
// DM_GFX_ZEROCOPY). Called for every plain pool the HLE initialises; nothing to map without the translator (route B maps pools itself:
// hle_etr_vkn_pool.c / _make.c). Silent: counted only.
static _Atomic uint64_t g_zc_calls;
void xbg_zc_pool_map(const void *owner, void *p, size_t n) { (void)owner; (void)p; (void)n; atomic_fetch_add_explicit(&g_zc_calls, 1, memory_order_relaxed); }
void xbg_zc_pool_unmap(const void *owner, void *p, size_t n) { (void)owner; (void)p; (void)n; atomic_fetch_add_explicit(&g_zc_calls, 1, memory_order_relaxed); }
uint64_t dm_vk_absent_zc_calls(void);
uint64_t dm_vk_absent_zc_calls(void) { return atomic_load_explicit(&g_zc_calls, memory_order_relaxed); }
void xbg_invoke_command_callback(cmd_t *command, size_t bytes) { (void)command; (void)bytes; absent("xbg_invoke_command_callback"); }
#endif
