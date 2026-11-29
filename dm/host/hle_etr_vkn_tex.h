// [ETERNAL route B] Textures alongside the old path (hle_etr_vkn_tex.c; plan 3.6, package 1.5) and the other resources
// (hle_etr_vkn_create.c: samplers, shader modules, the GPU-wait census). The shared pieces: dm/gfx/vkn/vkn_heap.h.
#ifndef DM_HLE_ETR_VKN_TEX_H
#define DM_HLE_ETR_VKN_TEX_H
#include <stddef.h>
#include <stdint.h>
#include "../gfx/vkn/vkn_heap.h"

// DM_VK_NATIVE_TEX as decided at install: 0 off, 1 on (default at DM_VK_NATIVE=2). DM_VK_NATIVE_TEXSIG: 0 off (default), 2 verify.
int etr_vkn_tex_level(void);
int etr_vkn_texsig_level(void);
// hle_etr_vkn.c etr_vkn_after_load (mode 2), after the pools: switches, vkn_heap, the five engine hooks, the NVN alongside wrappers,
// the TEXSIG thread. Nothing is patched unless every site holds the expected words.
void etr_vkn_tex_install(uint8_t *main_base, uint64_t main_size, uint64_t text_end);
void etr_vkn_tex_census(void);   // every 10 s (a line when something changed)
// hle_etr_vkn_create.c
void etr_vkn_create_install(uint8_t *main_base, uint64_t main_size, uint64_t text_end);
void etr_vkn_create_census(void);
void etr_vkn_create_cmp_by_use_set(int on);
int etr_vkn_create_cmp_by_use(void);
void etr_vkn_create_samp_fix_set(int on);
int etr_vkn_create_samp_fix(void);
uint64_t etr_vkn_samp_cmp_stripped(void);   // [ghostfix] ids: compare sampler in a plain sample (compare off)
uint64_t etr_vkn_samp_cmp_forced(void);     // [ghostfix] ids: plain sampler in a Dref sample (compare forced on)

// Shared by the two files: the guest return address of the NVN call being served (main offset; 0 = unknown), the engine function
// frame of this thread (hook index + 1, 0 = none) and its caller.
uint64_t etr_vkn_nvn_ra(void);
vkn_img *etr_vkn_tex_img(const void *nvn_texture);   // [2.4] our image of an NVN texture (NULL = none)
vkn_img *etr_vkn_tex_img_fmt(const void *nvn_texture, VkFormat *fmt);   // [С4/1 fast30] + the format it renders in (0 = the image's)
int etr_vkn_tex_frame(uint64_t *caller);
const char *etr_vkn_tex_hook_name(int k);   // k = frame value - 1
// [3.14 26.11] The texture epoch: moves with every texture Initialize / Finalize and every registration in the first texture pool (the id ->
// view table the draws and dispatches read). A draw's cached texture bindings hold while it is the one they were made under. And the
// per-thread cache of the id -> view answers (on by default; off = every answer under the record lock, as before): hits / misses since start.
uint64_t etr_vkn_tex_epoch(void);
// [3.14б 27.11] its parts: the registration count of one id of the first pool (0 = never registered) and the texture records' (Initialize / Finalize)
uint64_t etr_vkn_tex_id_gen(uint32_t id);
uint64_t etr_vkn_tex_rec_gen(void);
void etr_vkn_tex_idc_on(int on);
void etr_vkn_tex_idc_stats(uint64_t *hit, uint64_t *miss, uint64_t *lock_waits);

// ---- host-test doors ----
enum { ETR_TEXH_CREATE, ETR_TEXH_UPLOAD, ETR_TEXH_UPLOAD2, ETR_TEXH_STREAM, ETR_TEXH_FLUSHONLY, ETR_TEXH_N };
typedef struct { uint64_t x0, x1; } etr_r2;
typedef etr_r2 (*etr_texh_fn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
etr_texh_fn etr_vkn_tex_hook(int k);                       // the hook of engine function k (what the patched site reaches)
void etr_vkn_tex_set_original(int k, etr_texh_fn orig);    // the original (the trampoline on aarch64)
void etr_vkn_tex_set_test_ra(uint64_t ra);                 // not aarch64: what etr_vkn_nvn_ra reports on this thread
void etr_vkn_texsig_tick(void);                            // one pass of the TEXSIG thread (tests call it; the thread every 100 ms)
void etr_vkn_texsig_set_window_ms(uint32_t cover_ms, uint32_t judge_ms);
void etr_vkn_texsig_fault_tap(const void *addr, const void *uc);   // the nvn_dirty fault tap (signal-safe)
// [bufwr 28.11] DM_VK_NATIVE_BUFWRITE: a ClearBuffer (is_copy 0, value) / CopyBufferToBuffer (is_copy 1) of [a, a+n) just recorded into cb by
// context ctx: the texture images over the range are named and counted; a whole-cover ClearBuffer of 0 clears them to zero (the number).
int etr_vkn_tex_bufwrite(VkCommandBuffer cb, int ctx, uint64_t a, uint64_t n, int is_copy, uint32_t value);
int etr_vkn_tex_bufwrite_level(void);
void etr_vkn_tex_bufwrite_set(int on);
// [3.3 29.11] DM_VK_NATIVE_FLUSHRANGE as read at install (1 default: TexFlushOnly fills the written range - a physical pointer through our
// page map -, never-written zero-storage textures apart from the census fallback, fill marks merged / collapsed; 0 as before; 2 check)
int etr_vkn_tex_flushrange_level(void);
void etr_vkn_tex_flushrange_set(int v);
void etr_vkn_tex_bufwrite_stats(uint64_t out[8]);
#endif
