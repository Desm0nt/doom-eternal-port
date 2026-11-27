// [ETERNAL route B, ghost 27.11] DM_VK_NATIVE_DRAWDUMP_RT: everything one frame does to the listed images (see hle_etr_vkn_rtdump.c).
#ifndef HLE_ETR_VKN_RTDUMP_H
#define HLE_ETR_VKN_RTDUMP_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct etr_vkn_rec etr_vkn_rec;
struct vkn_img;
int etr_vkn_rtdump_install(void);                 // reads the switch, sets the pass event hook; the number of listed images (0 = off)
int etr_vkn_rtdump_on(void);                      // listed images and the switch on
int etr_vkn_rtdump_draw_want(etr_vkn_rec *r);     // 1 = this draw's targets hold a listed image in the frame being dumped (a line is taken)
int etr_vkn_rtdump_listed(const struct vkn_img *im);   // a listed image (by tag)
void etr_vkn_rtdump_draw_line(const char *s);    // the draw's line (built by hle_etr_vkn_draw.c)
void etr_vkn_rtdump_snapshot(etr_vkn_rec *r, int ctx);   // before an END_FRAME draw: the listed images seen this frame into pictures
void etr_vkn_rtdump_frame(uint64_t frame);       // every present: the pictures of earlier snapshots written out
// tests
void etr_vkn_rtdump_test_reset(const char *list, const char *dir);
uint64_t etr_vkn_rtdump_lines(void);
uint32_t etr_vkn_rtdump_pictures(void);
#ifdef __cplusplus
}
#endif
#endif
