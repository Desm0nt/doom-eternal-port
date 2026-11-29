// [ETERNAL route B, roadmap 4.3 28.11] The reduction chains as compute (docs/NATIVE_ROADMAP_2026-11-27.md step 4.3).
//
// A frame of the heavy spot has 49 pass begins; 34 of them are one full-target draw each - the depth pyramids, the bloom chain down and
// its blur, the exposure chain (work/AUDIT-1127.md 1.2). The PC build of the engine does these as compute dispatches. Here a pass of that
// kind is recorded as ONE DISPATCH of the player's own fragment shader in compute form (hle_etr_vkn_post_spv.h: what is taken and why the
// texels are the same): no pass begin, no load / store of the target on a tile GPU, no binning of a three-vertex draw.
//
// What must hold for a draw to go this way (anything else: the pass as recorded, counted by reason):
//   the program  its fragment key is in the list (DM_VK_NATIVE_POST_KEYS; default the seven chain shaders, `all` = every fragment shader
//                of the class), the fragment module is in the class, the vertex module only copies its input into gl_Position, no
//                other stage, no push-constant block in the fragment stage
//   the draw     a triangle list of three vertices, not indirect; the three positions (read from the engine's vertex stream) cover the
//                whole viewport and are not culled
//   the state    no blending, the target's channels all written, fill mode
//   the targets  one colour target, no depth target, a single-sample 2D level; viewport = scissor = the whole level; the image has the
//                STORAGE usage (given at creation to small R11G11B10F / R16F / R32F targets: etr_vkn_post_want_storage)
//   the pass     not open on this set (a full-target draw in the middle of a pass stays a draw)
// DM_VK_NATIVE_POST: 1 (default) the dispatch; 0 off - as before, the targets without the STORAGE usage; 2 verify - the pass is recorded
// as before AND the dispatch writes a scratch image from the same inputs, then the two are compared texel by texel on the GPU
// (hle_etr_vkn_post_cmp.comp); the census names every fragment key whose pictures differ (red).
#ifndef DM_HLE_ETR_VKN_POST_H
#define DM_HLE_ETR_VKN_POST_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "../gfx/vkn/vkn_rpass.h"
#ifdef __cplusplus
extern "C" {
#endif

int etr_vkn_post_mode(void) __attribute__((weak));   // 0 off, 1 on, 2 verify (after etr_vkn_post_install)
void etr_vkn_post_install(void) __attribute__((weak));
void etr_vkn_post_census(void) __attribute__((weak));
// hle_etr_vkn_tex.c, at the creation of a colour target: 1 = give it the STORAGE usage too (the caller checks the device takes it).
// group: -1 = no RTALIAS group of this format starts at its storage; 0 / 1 = the group's first image has no / the STORAGE usage - then
// that decision holds (a smaller dynamic-resolution step of a big target stays without it: counted `storage_grp_off`), so the images of
// one group never differ in usage (memory requirements, UBWC / AFBC) by their size alone.
int etr_vkn_post_want_storage(uint32_t vk_format, uint32_t w, uint32_t h, uint32_t samples, int plain_2d, int group) __attribute__((weak));

// hle_etr_vkn_draw.c, when a graphics program is built (any thread): its final fragment / vertex words and its set layout's bindings.
typedef struct etr_vkn_post_prog {
    const void *prog; uint64_t fs_key, vs_key;
    const uint32_t *fs, *vs; size_t nfs, nvs;
    const VkDescriptorSetLayoutBinding *lb; uint32_t nlb;      // the program set as the draw path made it (stage flags are replaced)
    int heaps; VkDescriptorSetLayout hl[2];                    // 1 = the layout's sets 0 / 1 are the texture / sampler heaps, the program set is 2
    int other_stages, fs_push;                                 // tessellation / geometry stages present; the fragment stage reads push constants
    uint16_t vs_inputs;
} etr_vkn_post_prog;
int etr_vkn_post_program(const etr_vkn_post_prog *p) __attribute__((weak));   // 1 = a candidate (the draw path asks etr_vkn_post_try for its draws)
int etr_vkn_post_key_wanted(uint64_t fs_key) __attribute__((weak));           // (cheap: before the caller copies the words)

// hle_etr_vkn_draw.c, a draw of a candidate program, after its buffers are known and before its pass begins.
typedef struct etr_vkn_post_draw {
    int ctx; vkn_rp_rec *rp; VkCommandBuffer cb; const void *prog;
    int tri_list, count, indirect;
    float vp[4]; int32_t sc[4]; int ever;                      // etr_vkn_state_dyn_get: bit 0 a viewport was set, bit 1 a scissor
    uint64_t state_word;
    int tri_ok; float tri[3][4];                               // the three vertices as the copying vertex stage hands them on (0 = not readable)
    // the program's bindings as this draw resolves them, written into a new set of layout l (+ the dynamic offsets in binding order); 0 = ok
    int (*set)(void *u, VkDescriptorSetLayout l, VkDescriptorSet *set, uint32_t *ndyn, uint32_t *dyn); void *u;
} etr_vkn_post_draw;
enum { ETR_POST_DYN = 32 };
// 0 = not this way (draw as recorded); 1 = recorded as a dispatch (the caller skips the draw); 2 = verify: draw as recorded, then call
// etr_vkn_post_after right after the draw's commands.
int etr_vkn_post_try(const etr_vkn_post_draw *d) __attribute__((weak));
void etr_vkn_post_after(int ctx, vkn_rp_rec *rp, VkCommandBuffer cb) __attribute__((weak));

uint64_t etr_vkn_post_stat(const char *name) __attribute__((weak));   // host tests / the census of others
void etr_vkn_post_test_reset(void) __attribute__((weak));             // host tests: forget the programs, read the switches again
void etr_vkn_post_test_result(const uint32_t *r) __attribute__((weak));   // host tests: the eight result words every comparison reads (NULL = the GPU's)

#ifdef __cplusplus
}
#endif
#endif
