// [ETERNAL route B, roadmap 7.1 / 7.2 3.12] DM_VK_NATIVE_GATHEREXT: shader modules for a device without shaderImageGatherExtended.
// The rewrite and why: hle_etr_vkn_gext_spv.h (every pack module declares the capability, five use it; exact lowering).
//   DM_VK_NATIVE_GATHEREXT  1 (default, policy table row VKN_RB_GATHEREXT) every module route B makes (vkn_module_create: the bundles after
//                           the chains, our own TAA module, the merged / fused modules) goes through the lowering when the device - as
//                           the backend sees it, DM_GFX_SIM_GPU=powervr included - lacks shaderImageGatherExtended; elsewhere nothing
//                           runs (one load of a decided flag per module); 2 = on every device (the picture check of the lowered modules on
//                           Turnip); 0 = off (modules as they are: on such a device every module is refused by the driver).
// A refused module (a non-constant Offset, ...) is made as it was - the driver may refuse it; the census line names how many and why.
#ifndef DM_HLE_ETR_VKN_GEXT_H
#define DM_HLE_ETR_VKN_GEXT_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

int etr_vkn_gext_active(void) __attribute__((weak));   // 1 = modules are lowered (decided once the device exists)
// vkn_heap.c vkn_module_create's hook: n > 0 = *out (malloc'ed) holds the n words to make the module from; 0 = the words as they are.
size_t vkn_module_rewrite(const uint32_t *w, size_t n, uint32_t **out) __attribute__((weak));
void etr_vkn_gext_census(void) __attribute__((weak));
uint64_t etr_vkn_gext_stat(const char *name) __attribute__((weak));   // host tests: "seen", "lowered", "gathers", "refused", "plain"
void etr_vkn_gext_test_reset(void) __attribute__((weak));             // host tests: decide again at the next module

#ifdef __cplusplus
}
#endif
#endif
