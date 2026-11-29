// [ETERNAL route B 3.1 29.11] Render targets over shared memory, as NVN pool storage (hle_etr_vkn_rtalias.c; docs/NATIVE_ROADMAP_2026-11-27.md 3.1).
// The census of 29.11 (work/ab/f36-r6a.log): 5050 MB of our images are 6450 render targets in pool type 3, almost all of them rows of the
// dynamic-resolution steps of one target (1280x720, 1272x716, 1264x711 ...) that the engine places at the SAME storage start (alias census:
// "same start + other shape" target-target 6318); all the engine's pools together are 370-570 MB. Route B gave each texture its own memory.
// DM_VK_NATIVE_RTALIAS:
//   1 (default at DM_VK_NATIVE=1) a target's image is bound into the memory of its GROUP: one memory range per run of targets over the same
//     storage (the first target's size), each image at its storage offset - two images share bytes exactly where (and only where) the
//     engine's textures share storage on the Switch; anything that does not fit that rule keeps its own memory (counted by reason);
//   2 the same + red lines for the first 16 writes by one image of a group in the frame another image over the same bytes wrote (an alias
//     used twice in one frame: transient aliasing, legal, named);
//   0 own memory for every image (before 29.11).
// DM_VK_NATIVE_RTALIAS_DEPTH 0 (default) / 1: depth / stencil targets too (Turnip keeps its LRZ state inside a depth image's memory: off until
//   a phone run says it is safe). DM_VK_NATIVE_RTALIAS_TYPES: mask of the engine's pool types (default 0x8 = type 3, where the targets live;
//   bit 8 a virtual pool, bit 9 an unknown pool).
#pragma once
#include <stdint.h>
#include "hle_etr_vkn_alias.h"
#ifdef __cplusplus
extern "C" {
#endif
int etr_vkn_rtalias_install(int native);   // once (hle_etr_vkn_tex.c install); returns the level
int etr_vkn_rtalias_level(void);
// texture t (pool type ptype) got the new image im (no memory yet): 1 = bound into its group's memory, 0 = not (the caller binds its own)
int etr_vkn_rtalias_place(const etr_al_tex *t, int ptype, vkn_img *im);
// t holds the image of another texture over the same storage (hle_etr_vkn_alias.c share): a member of that image's group too
void etr_vkn_rtalias_join(const etr_al_tex *t, vkn_img *im);
// [4.3 29.11] the group that starts exactly at storage lo: its first image's VkFormat / VkImageUsageFlags (0 = found, -1 = none or off).
// hle_etr_vkn_tex.c asks it before it makes a target over lo: the later rows of one target take the first row's STORAGE decision, so a
// group never holds images that differ in usage only because of their size (hle_etr_vkn_post.h etr_vkn_post_want_storage)
int etr_vkn_rtalias_start_usage(const void *lo, uint32_t *vk_format, uint32_t *usage);
void etr_vkn_rtalias_drop(const void *obj, uint64_t serial, const void *storage);   // t goes (finalize, initialised again, table full)
void etr_vkn_rtalias_written(uint32_t ctx, vkn_img *const *imgs, uint32_t n);      // vkn_rpass written hook (through hle_etr_vkn_alias.c)
void etr_vkn_rtalias_census(void);         // every 10 s: the "[vkn] rtalias [3.1]" line when something changed
uint64_t etr_vkn_rtalias_stat(const char *name);
void etr_vkn_rtalias_test_reset(int level, int depth, uint32_t types);
#ifdef __cplusplus
}
#endif
