// [ETERNAL route B, roadmap 4.3 28.11] The reduction chains as compute: the SPIR-V side (pure C, no Vulkan, no state; host tests use it
// alone). docs/NATIVE_ROADMAP_2026-11-27.md step 4.3, hle_etr_vkn_post.c is the driver side.
//
// The player's own translated fragment shader of a one-draw full-target pass becomes a compute shader that writes the same texels:
//   gl_FragCoord            -> a Private vec4 written at the top of main from gl_GlobalInvocationID: (x + 0.5, y + 0.5, 0, 1) - the pixel
//                              centre the rasteriser gives a fragment of a single-sample target, bit for bit
//   the output of location 0 -> a Private vec4; before every return of main: imageStore(target, ivec2(id.xy), value)
//   invocations outside the target (the 8 x 8 workgroup grid rounds up) return at once
// The body is not touched: the same instructions, decorations (NoContraction of the translator's `precise`) and bindings.
// Only a fragment shader that cannot tell the difference is taken (etr_vkn_post_fs_class): its only input is gl_FragCoord and only .x / .y
// of it are read; one output, location 0, a float vec4; no discard, no derivative, no implicit-LOD sample (they need derivatives), no
// depth / sample-mask output, no helper-invocation or subgroup operation. Nothing of the game's or the PC version's shader text is shipped:
// the rule works on whatever module the player's pack holds.
#ifndef DM_HLE_ETR_VKN_POST_SPV_H
#define DM_HLE_ETR_VKN_POST_SPV_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { ETR_POST_OK, ETR_POST_W_SPV, ETR_POST_W_STAGE, ETR_POST_W_MODE, ETR_POST_W_INPUT, ETR_POST_W_OUTPUT, ETR_POST_W_OP, ETR_POST_W_FRAGCOORD,
       ETR_POST_W_FORMAT, ETR_POST_W_TYPES, ETR_POST_W_MEM, ETR_POST_W_N };
const char *etr_vkn_post_why(int why);
typedef struct etr_vkn_post_fs {
    int why; uint32_t op;                 // the refusal and the opcode / id that caused it
    uint32_t fragcoord, out_var;          // ids (0 = the shader has no gl_FragCoord)
    uint32_t main_fn, returns;            // the entry function, its OpReturn count
} etr_vkn_post_fs;
// 0 = the fragment module is in the class (o filled); else the refusal (also in o->why).
int etr_vkn_post_fs_class(const uint32_t *w, size_t n, etr_vkn_post_fs *o);
// The compute module: the target as a write-only storage image of SPIR-V ImageFormat `image_format` at (set, binding), LocalSize 8 x 8.
// 0 = refused (o->why), else the word count (*out malloc'ed).
enum { ETR_POST_LOCAL = 8 };
size_t etr_vkn_post_fs2cs(const uint32_t *w, size_t n, uint32_t set, uint32_t binding, uint32_t image_format, uint32_t **out, etr_vkn_post_fs *o);
// SPIR-V ImageFormat of a VkFormat value a chain target has (0 = not one we write); *extended = needs StorageImageExtendedFormats.
uint32_t etr_vkn_post_image_format(uint32_t vk_format, int *extended, uint32_t *channels);
// 1 = the vertex module only copies its one vec4 input (*location) into gl_Position: straight-line main, no other output location.
int etr_vkn_post_vs_passthrough(const uint32_t *w, size_t n, uint32_t *location);
// 1 = the triangle of clip-space vertices p[3][4] (w = 1 each, z inside 0..1) covers every pixel centre of the viewport and is not
// culled: cull 0 none / 1 front / 2 back, front_ccw as NVN's FrontFace (1 = CCW) in NVN's window (y up, as OpenGL).
int etr_vkn_post_tri_covers(const float p[3][4], int cull, int front_ccw);

#ifdef __cplusplus
}
#endif
#endif
