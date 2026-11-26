// [ETERNAL route B] [С4/1 fast28 26.11] Faults of our driver (hle_etr_vkn_fault.c). fast28's first level: at 10:21:29 every vkQueueSubmit
// failed with VK_ERROR_DEVICE_LOST (-4) after the GPU spent 2.8 s on one frame, and the frames went on failing (presents 0, "the game
// hung"). This module:
//   - crumbs: per context, the counts and the last 8 dispatches / draws of the current and the previous recording (written by the
//     context's recording thread, relaxed atomics); the FIRST failing submit prints them with the VkResult and the contexts it carried;
//   - DM_VK_NATIVE_FAULTCHECK (default 7): bit 1 a finalized texture's heap entries go to the placeholder (no descriptor naming freed
//     memory), bit 2 an image the GPU wrote (a render target, a storage image) is not refilled from its storage by a range signal or the
//     census fallback (the brief's "ghost of the lobby" suspect; counted), bit 4 VK_ERROR_DEVICE_LOST latches: nothing is submitted or
//     presented any more (vkn_mtf);
//   - DM_VK_NATIVE_ZEROSINK (default 1): a storage block without a resource gets a zeroed block of its recording, never the shared zero
//     block that zero uniform blocks and the zero vertex stream read (a writer scribbled on it; the old path: "a writer must not scribble
//     on the shared buffer", xbg_game.cpp ubo_storage / readback_buffer);
//   - census lines `[vkn] submits [С4/1 fast28]` and `[vkn] faults [С4/1 fast28]` every 10 s.
#ifndef DM_HLE_ETR_VKN_FAULT_H
#define DM_HLE_ETR_VKN_FAULT_H
#include <stdint.h>
#include "../gfx/vkn/vkn_heap.h"
#ifdef __cplusplus
extern "C" {
#endif

enum { ETR_FC_FINALIZE = 1, ETR_FC_REFILL = 2, ETR_FC_LOST = 4, ETR_FC_ALL = 7 };
int etr_vkn_faultcheck(void);    // DM_VK_NATIVE_FAULTCHECK as decided (read at the first call)
int etr_vkn_zero_sink(void);     // DM_VK_NATIVE_ZEROSINK as decided
void etr_vkn_fault_install(void);   // the switches, the vkn_mtf failure hook (DM_VK_NATIVE=1, after the frame's install)
// crumbs (the context's recording thread)
void etr_vkn_fault_dispatch(int ctx, uint64_t rid, uint64_t key, int indirect, uint32_t x, uint32_t y, uint32_t z);
void etr_vkn_fault_draw(int ctx, uint64_t rid, uint64_t key, int indirect, uint32_t count);
// an image the GPU writes (render target / storage image): marked; refills by range / census refused (bit 2). The texture fill asks:
int etr_vkn_fault_refill_refused(const vkn_img *im, int range_or_census);   // 1 = refuse (counted)
void etr_vkn_fault_mark_written(vkn_img *im);
// counters other files bump (finalized heap entries cleared, zero-sink binds)
void etr_vkn_fault_note(int what, uint64_t n);
enum { ETR_FN_FIN_CLEARED, ETR_FN_FIN_SCANS, ETR_FN_SINK_DRAW, ETR_FN_SINK_COMP, ETR_FN_REFILL_ALLOWED, ETR_FN_N };
void etr_vkn_fault_census(void);
// host tests
uint64_t etr_vkn_fault_stat(const char *name);
void etr_vkn_fault_report(int result, uint32_t ctx_mask, int what);   // the hook itself
void etr_vkn_fault_test_reset(void);

#ifdef __cplusplus
}
#endif
#endif
