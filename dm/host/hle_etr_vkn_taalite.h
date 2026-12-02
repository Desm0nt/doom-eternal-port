// [ETERNAL route B, roadmap 5.7 2.12] TAA and the last pass for the phone: the driver side (docs/NATIVE_ROADMAP_2026-11-27.md step 5.7).
//
// The frame ends with three full-screen passes: the TAA resolve (878e6df8b2c02192, 0,62 ms on A750; Mali-G52 load/store bound 57
// cycles a pixel - 64 registers and a 104-byte stack), the post process (1aaf8a5da96a2354) and the last pass with the interface layer
// (075e875d58d544ba). Two of them get our own fragment stage (hle_etr_vkn_taalite_spv.h: what changes and why; host-tested against
// the translated ones in the SPIR-V interpreter). The post process keeps its own: it samples the TAA result at a distorted uv (heat
// haze) and the last pass samples it at 3 x 3 (B-spline + sharpening), so neither fuses with its neighbour per pixel.
//
// DM_VK_NATIVE_TAALITE: 1 (default) our modules - at the program's build the bundle's fragment SPIR-V is replaced by ours when the
// bundle's binding table fits (etr_vkn_taalite_iface), else the translated one stays (counted with its reason); 0 the translated
// modules (as before); 2 verify - the translated modules draw, and at each of their draws our module's compute form
// (hle_etr_vkn_post_spv.h, the same bindings) writes a scratch image from the same inputs; after the draw the two are compared on the
// GPU (hle_etr_vkn_taalite_cmp.comp): the size of the difference in 8-bit display steps (TAA's HDR through x / (1 + x) and sRGB, the
// last pass as it is) - largest, mean, texels over 1 / 4 steps, NaN / infinity on one side. DM_VK_NATIVE_TAALITE_MASK: which passes
// (bit 0 TAA, bit 1 the last pass; default 3).
#ifndef DM_HLE_ETR_VKN_TAALITE_H
#define DM_HLE_ETR_VKN_TAALITE_H
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "../gfx/vkn/vkn_rpass.h"
#include "hle_etr_vkn_post.h"
#ifdef __cplusplus
extern "C" {
#endif

int etr_vkn_taalite_mode(void) __attribute__((weak));        // 0 / 1 / 2 (the switch, read once)
void etr_vkn_taalite_install(void) __attribute__((weak));
void etr_vkn_taalite_census(void) __attribute__((weak));
// gbuild, a fragment bundle just read (any build thread): =1 and a key of ours whose bundle fits -> *words / *nw become a malloc'ed copy
// of our module (the old words freed) and 1 is returned; =2 and fits -> *alt / *nalt a malloc'ed copy of ours for the verify, the words
// stay, 2 is returned; else 0 (the bundle's module stays). regen: a program built again (not counted again).
int etr_vkn_taalite_swap(uint64_t fs_key, const void *binds, uint32_t nbind, uint32_t **words, size_t *nw, uint32_t **alt, size_t *nalt, int regen) __attribute__((weak));
// =2, after the program's set layout: its verify form (p->fs = our module after the same set rewrite / chain as the program's). 1 = a candidate.
int etr_vkn_taalite_program(const etr_vkn_post_prog *p) __attribute__((weak));
// =2, a draw of a candidate (after its buffers, before its pass): 2 = the dispatch is recorded, call etr_vkn_taalite_after right after
// the draw's commands; 0 = not this draw (counted).
int etr_vkn_taalite_try(const etr_vkn_post_draw *d) __attribute__((weak));
void etr_vkn_taalite_after(int ctx, vkn_rp_rec *rp, VkCommandBuffer cb) __attribute__((weak));

uint64_t etr_vkn_taalite_stat(const char *name) __attribute__((weak));      // host tests / the census
void etr_vkn_taalite_test_reset(void) __attribute__((weak));                // host tests: read the switches again, forget the programs
void etr_vkn_taalite_test_result(const uint32_t *r) __attribute__((weak));  // host tests: the result words a comparison is read as (NULL = the GPU's)

#ifdef __cplusplus
}
#endif
#endif
