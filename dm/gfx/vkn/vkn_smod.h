// [ETERNAL route B 1.3 27.11] The shader-module store: SPIR-V is not kept after the pipelines are built (roadmap 1.3, audit К2:
// "modules: SPIR-V 221,7 MB of the 64 MB cap" - every program's VkShaderModule lived as long as the program, and a driver keeps the
// module's SPIR-V words inside it: Turnip / Mesa vk_shader_module copies them, the stock driver too).
//
// What it does:
//   * every module vkn_heap.c's vkn_module_create makes is registered here (bytes; at =0 / =2 also a hash of its words), so the census
//     shows the bytes of the LIVE modules (not the bytes ever made);
//   * a module of a program can be ADOPTED: the caller gets a token (an opaque VkShaderModule value that is not a Vulkan object) and
//     stores the token where it stored the module. The real module is held in a budget (DM_VK_NATIVE_SPV_MB, least recently used out);
//     a dropped one is made again from the pack by the owner's regen function (hle_etr_vkn_draw.c: the program's build re-run) when a
//     pipeline build needs it. The regenerated words must hash the same as the first ones (counted, red line otherwise);
//   * the graphics pipeline build (vkn_pso.c) turns tokens into real modules (vkn_smod_acquire, pinned while it builds) and lets them
//     go after it (vkn_smod_release). Everything else treats the token as the module's identity (presence, equality, facts).
//
// DM_VK_NATIVE_SPV_KEEP: 0 (default) = the above; 1 = as before (no tokens, every module kept; the registry only counts bytes);
// 2 = verify: as 0, and every pipeline build ALSO makes its tokens' modules again and compares their hash with the kept / first one
// (the kept module is used; the copy is destroyed) - the regen path checked on every build.
// The weak declarations let a link without this file (DOS2, other host tests) behave as before (=1, no registry).
#ifndef DM_VKN_SMOD_H
#define DM_VKN_SMOD_H
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#ifdef VKN_SMOD_IMPL
#define VKN_SMOD_WEAK
#else
#define VKN_SMOD_WEAK __attribute__((weak))
#endif
#ifdef __cplusplus
extern "C" {
#endif

int vkn_smod_keep(void) VKN_SMOD_WEAK;   // the mode above (env once; the test setter wins)
// vkn_heap.c: a real module made / about to be destroyed. destroying: 1 = m was a token (handled here: the caller stops), 0 = a real one
// (forgotten here; the caller destroys it)
void vkn_smod_made(VkShaderModule m, const uint32_t *words, size_t n) VKN_SMOD_WEAK;
int vkn_smod_destroying(VkShaderModule m) VKN_SMOD_WEAK;

// The owner's regen: make the modules of ctx again and hand each to its token (vkn_smod_refill). 0 = done. Called by vkn_smod_acquire on
// the pipeline builder's thread, no lock of this store held.
typedef int (*vkn_smod_regen_fn)(void *ctx);
// real (made by vkn_module_create) -> its token; VK_NULL_HANDLE = not adopted (=1, unknown module, no memory): the caller keeps real.
VkShaderModule vkn_smod_adopt(VkShaderModule real, vkn_smod_regen_fn fn, void *ctx) VKN_SMOD_WEAK;
// regen: real for token tok. 0 = taken, 1 = tok has a module already (real compared, destroyed), -1 = tok is not a token (real destroyed)
int vkn_smod_refill(VkShaderModule tok, VkShaderModule real) VKN_SMOD_WEAK;
// 1 = m is a live token
int vkn_smod_is_token(VkShaderModule m) VKN_SMOD_WEAK;
// The pipeline build: out[i] = the real module of in[i] (a token made again if dropped, pinned; any other value as it is). 0 = every
// module there, -1 = a regen failed (the build must fail; released already). vkn_smod_release unpins and trims to the budget.
int vkn_smod_acquire(const VkShaderModule *in, VkShaderModule *out, int n) VKN_SMOD_WEAK;
void vkn_smod_release(const VkShaderModule *in, int n) VKN_SMOD_WEAK;

typedef struct vkn_smod_stats {
    uint64_t live, live_bytes, peak_bytes;                     // every real module registered (tokens' and the others')
    uint64_t tokens, held, held_bytes, budget;                 // tokens alive, those with a real module now, its bytes, the budget
    uint64_t adopted, dropped, dropped_bytes;                  // ever adopted; real modules dropped by the budget
    uint64_t regens, regen_ns, regen_max_ns, regen_fail;       // owner regens asked by builds (each makes a program's modules again)
    uint64_t refills, mismatch, verified, untracked;           // modules handed back, hash differs, =2 checks, registry full
    int keep;
} vkn_smod_stats;
void vkn_smod_stats_get(vkn_smod_stats *s) VKN_SMOD_WEAK;
// host tests: the mode and the budget (bytes; <0 = the env's), and back to nothing (only with no module alive)
void vkn_smod_test_set(int keep, int64_t budget) VKN_SMOD_WEAK;

#ifdef __cplusplus
}
#endif
#endif
