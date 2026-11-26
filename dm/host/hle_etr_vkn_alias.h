// [ETERNAL route B, С4/1 fast30 26.11] Texture storage ALIASING (hle_etr_vkn_alias.c; docs/NATIVE_PLAN_2026-11-25.md 3.6 «наложение хранилищ»):
// engine textures placed over the same pool storage as another live texture. On the Switch they ARE one memory; route B gave every NVN
// texture its own VkImage (package 1.5), so a texture read after another one wrote the same storage kept its own last write (the lobby
// ghost of fast29 / fast30). DM_VK_NATIVE_ALIAS: 1 (default at DM_VK_NATIVE=1) share / copy as below; 0 = fast30 (census only; the
// default at DM_VK_NATIVE=2, where the old path draws).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "../gfx/nvn/nvn_tex.h"
#include "../gfx/vkn/vkn_heap.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct etr_al_tex {
    const void *obj; uint64_t serial; const uint8_t *lo; uint64_t size;   // the NVNtexture, its serial, its storage
    nvn_texdesc d;                                                        // the engine's description
    vkn_img_desc id; VkFormat vf; uint8_t sub, has_id;                    // the image it needs (hle_etr_vkn_tex.c image_desc; has_id 0 = none)
} etr_al_tex;
int etr_vkn_alias_level(void);            // DM_VK_NATIVE_ALIAS as decided at install (0 / 1)
void etr_vkn_alias_install(int native);   // reads the switch once (native: DM_VK_NATIVE=1); at 1 sets vkn_rpass's written hook
// Before an image is made for t (nvnTextureInitialize): the census of what t overlaps, and when DM_VK_NATIVE_ALIAS=1 a live image of a
// texture over the SAME storage that t can be: returned pinned (t is in the index then), *fmt = the format t views / renders it in.
// NULL = t makes its own image and calls etr_vkn_alias_own.
vkn_img *etr_vkn_alias_share(const etr_al_tex *t, VkFormat *fmt);
void etr_vkn_alias_own(const etr_al_tex *t, vkn_img *img);   // t's own image (NULL = none) into the index; same-shape kept pairs get a copy link
// t (obj + serial) goes (finalize, initialised again, table full): 1 = img has no other holder now (the caller releases it), 0 = kept.
int etr_vkn_alias_drop(const void *obj, uint64_t serial, const void *storage, vkn_img *img);   // storage: its start (NULL = search all)
// vkn_rpass written hook: the images a pass / an image clear just wrote; their kept partners (same shape, no shared image) get a copy.
void etr_vkn_alias_written(VkCommandBuffer cb, uint32_t ctx, vkn_img *const *imgs, uint32_t n);
// The stale census (hle_etr_vkn_stale.c): what else lives over the storage of image im ("" = nothing). Chars written.
int etr_vkn_alias_note(const vkn_img *im, char *buf, size_t n);
void etr_vkn_alias_census(void);          // every 10 s (a line when something changed)
uint64_t etr_vkn_alias_stat(const char *name);
void etr_vkn_alias_test_reset(int level);
#ifdef __cplusplus
}
#endif
