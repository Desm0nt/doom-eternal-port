// [ETERNAL route B, ghost6 29.11] DM_VK_NATIVE_LOADCLEAR: the scene's colour targets cleared once at every level load (see
// hle_etr_vkn_loadclr.c).
#ifndef HLE_ETR_VKN_LOADCLR_H
#define HLE_ETR_VKN_LOADCLR_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct vkn_img;
int etr_vkn_loadclr_install(void);                           // reads the switch (once), logs it; 1 = on
int etr_vkn_loadclr_on(void);
void etr_vkn_loadclr_target(struct vkn_img *im, int ctx, int idx);   // SetRenderTargets: colour target idx of context ctx (0..12)
void etr_vkn_loadclr_frame(uint64_t frame);                   // every present: a new level-load anchor -> the clear
// The clear itself over a candidate list (the frame path takes it from hle_etr_vkn_tex.c): the number of images cleared.
uint32_t etr_vkn_loadclr_run(uint32_t frame, struct vkn_img *const *imgs, uint32_t n, uint32_t load_n);
// hle_etr_vkn_tex.c: the live images marked by etr_vkn_loadclr_target (unique), up to cap; the count found
uint32_t etr_vkn_tex_lclr_imgs(struct vkn_img **out, uint32_t cap);
// tests
void etr_vkn_loadclr_test_reset(int on);
uint64_t etr_vkn_loadclr_stat(const char *what);   // "events", "cleared", "recent", "size", "notready", "scene_w", "scene_h"
#ifdef __cplusplus
}
#endif
#endif
