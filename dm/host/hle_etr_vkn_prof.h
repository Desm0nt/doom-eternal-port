// [ETERNAL route B 2.8 / 2.10 / 2.11] Measurement of our own driver, the game side (hle_etr_vkn_prof.c; core: dm/gfx/vkn/vkn_mprof.h).
#ifndef DM_HLE_ETR_VKN_PROF_H
#define DM_HLE_ETR_VKN_PROF_H
#include <stdint.h>
struct vkn_img;
// hle_etr_vkn.c etr_vkn_after_load, DM_VK_NATIVE=1, after the frame / pass install: DM_VK_NATIVE_PROF, DM_VK_NATIVE_DUMP. 0 = ok.
int etr_vkn_prof_install(void);
// hle_etr_vkn_frame.c n_present, after the present's submit: frame = the present's number (1-based), presented = our image shown.
void etr_vkn_prof_present(uint64_t frame, const struct vkn_img *presented);
void etr_vkn_prof_census(void);   // the 10 s census thread (DM_VK_NATIVE=1)
int etr_vkn_prof_level(void);     // DM_VK_NATIVE_PROF as decided at install
// hle_etr_vkn_create.c: the key of one stage of a program (stage: 0 vertex .. 4 fragment, as the module table keeps them); 0 = none / unknown
uint64_t etr_vkn_create_stage_key(const void *nvn_program, int stage);
#endif
