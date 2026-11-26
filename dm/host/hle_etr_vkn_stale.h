// [ETERNAL route B, pic29 26.11] Stale sampled images (hle_etr_vkn_stale.c): which render target / storage image a draw or dispatch samples
// long after its last write - the fast29 "lobby ghost" hunt. DM_VK_NATIVE_STALE (1 = count, default; 0 = off), DM_VK_NATIVE_STALE_FRAMES.
#pragma once
#include <stdint.h>
#include "../gfx/vkn/vkn_heap.h"
#ifdef __cplusplus
extern "C" {
#endif
int etr_vkn_stale_on(void);                       // reads the switches once (install)
void etr_vkn_stale_frame(uint64_t frame);         // every present (etr_vkn_pass_frame_end): the frame of the write stamps
// a texture binding of a draw (compute 0) / dispatch (1) in context ctx samples im (texture pool id): 1 = it is stale (counted)
int etr_vkn_stale_sampled(const vkn_img *im, uint32_t id, int ctx, int compute);
void etr_vkn_stale_census(void);
void etr_vkn_stale_draw_key(uint64_t key);       // [С4/1 fast30] the draw being resolved on this thread (its fragment, else vertex key)
void etr_vkn_stale_test_reset(int on, uint32_t frames);
uint64_t etr_vkn_stale_stat(const char *name);
#ifdef __cplusplus
}
#endif
