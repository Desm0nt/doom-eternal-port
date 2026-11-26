// [ETERNAL route B] [С4/1 fast28 26.11] The view a shader binding needs (hle_etr_vkn_view.c). The first level on our driver (fast28) drew
// the far world GREEN / white: the engine's compute writes the R11G11B10F froxel volume / scene through R32ui storage images (shader
// 4b251970f0dd0f51 bindings 47 / 53, 3D; 16 more 2D bundles) and our storage descriptor was the texture's heap view in ITS format
// (B10G11R11): a typed R32ui access through a float view is undefined (KB SH-08, the old path's xbg_game.cpp storage_int_view /
// spirv_storage_formats / dim_check). Rules here = the translator's:
//   storage image, formatless (flags & 3) with an integer scalar: the integer view of the texel size (R8 / R16 / R32 / R32G32 / R32G32B32A32)
//                  when the image's view format is not integer (DM_GFX_STORAGE_FORMATLESS_INT);
//                  declared format (SPIR-V ImageFormat of the final module) of the texel size with an integer scalar: that format
//                  (DM_GFX_STORAGE_EXACT); another size: kept, counted (the translator's "no compatible view");
//                  else an integer scalar on a 4-byte image: R32_UINT / R32_SINT (the old R32 rule); always the identity swizzle
//                  (VUID-VkWriteDescriptorSet-descriptorType-00336);
//   any image binding with a reflected shape (flags bit 31, dim bits 8..10: 2 = 3D, 5 = buffer): a 3D image gets a 3D view whatever its
//                  registered view says; 3D against not-3D -> the zero image of the SHADER's shape (DM_GFX_DIM_FIX: 0201c738d3d5d31d
//                  binds RGBA8 2D textures at 3D samplers).
// DM_VK_NATIVE_VIEWFIX: bits 1 storage formats + swizzle, 2 shapes, 4 RGBX alpha one (heap views of NVN formats 0x37 / 0x6d, the
// translator's view()); default 7, 0 = the fast28 views. Census line `[vkn] views [С4/1 fast28]` every 10 s.
#ifndef DM_HLE_ETR_VKN_VIEW_H
#define DM_HLE_ETR_VKN_VIEW_H
#include <stddef.h>
#include <stdint.h>
#include "../gfx/vkn/vkn_heap.h"
#ifdef __cplusplus
extern "C" {
#endif

enum { ETR_VF_STORAGE = 1, ETR_VF_SHAPE = 2, ETR_VF_RGBX = 4, ETR_VF_ALL = 7 };
void etr_vkn_view_install(void);   // reads the switches (once; idempotent; the users call it lazily too)
int etr_vkn_view_level(void);      // DM_VK_NATIVE_VIEWFIX as decided

// What a bundle binding asks for (xbg_shader_binding flags + the SPIR-V declaration).
typedef struct etr_vkn_need { uint8_t storage, has_dim, dim, arrayed, scalar, formatless, declared, pad; } etr_vkn_need;
void etr_vkn_need_of(uint32_t flags, int storage, uint32_t declared, etr_vkn_need *n);
// Set-0 storage images of a module: binding -> declared SPIR-V ImageFormat (xbg_game.cpp spirv_storage_formats). Returns the count.
int etr_vkn_view_spv_formats(const uint32_t *w, size_t n, uint32_t *bind, uint8_t *fmt, int cap);
VkFormat etr_vkn_view_spirv_format(uint32_t f, unsigned *bytes);   // VK_FORMAT_UNDEFINED: Unknown / not mapped
unsigned etr_vkn_view_fmt_bytes(VkFormat f);                         // texel bytes of an uncompressed colour format, 0 = other
int etr_vkn_view_fmt_int(VkFormat f);                                 // 1 uint, 2 sint, 0 not an integer format

enum { ETR_VP_SAME, ETR_VP_CHANGED, ETR_VP_NULL };
// The rule: the registered view `reg` of image `img` -> *out. ETR_VP_NULL = bind the zero image of the shader's shape.
int etr_vkn_view_pick(const vkn_img_desc *img, const vkn_view_desc *reg, const etr_vkn_need *n, vkn_view_desc *out);
VkImageView etr_vkn_view_null(const etr_vkn_need *n);   // the zero image of the shape (GENERAL); VK_NULL_HANDLE = refused
// A texture-pool id at a binding: the heap's view, or the view the binding needs. 1 = *v set (*is_null: the shape's zero image, layout
// GENERAL, *img NULL), 0 = no texture (the caller's placeholder). Uses hle_etr_vkn_tex.c's etr_vkn_tex_id_view_desc (weak).
int etr_vkn_view_bind(uint32_t id, const etr_vkn_need *n, VkImageView *v, VkImageUsageFlags *u, uint64_t *gen, vkn_img **img, int *is_null);
void etr_vkn_view_census(void);
uint64_t etr_vkn_view_stat(const char *name);   // host tests
void etr_vkn_view_test_reset(void);             // host tests: switches read again, counters zero, the zero images forgotten
// hle_etr_vkn_tex.c (counted there, printed here): heap views made 3D for a 3D image / alpha forced to one for an RGBX format
void etr_vkn_view_note_heap(int forced3d, int rgbx);

#ifdef __cplusplus
}
#endif
#endif
