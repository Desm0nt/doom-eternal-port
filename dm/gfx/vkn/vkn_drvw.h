// [ETERNAL route B 4.3 27.11] The weak doors of route B's driver corrections (dm/host/hle_etr_vkn_drv.c, rules in hle_etr_vkn_drv.h) for the
// core and route B's other files: a link without that file (other packages' host tests, DOS2) changes nothing. Creation sites wrap their
// one vkCreate* call: `const int lk = vkn_drvw_lock(); ... vkCreateX(...) ...; vkn_drvw_unlock(lk);` (DM_GFX_PIPE_SERIAL, PowerVR).
#ifndef DM_VKN_DRVW_H
#define DM_VKN_DRVW_H
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#ifdef __cplusplus
extern "C" {
#endif
int vkn_drv_lock(void) __attribute__((weak));
void vkn_drv_unlock(int took) __attribute__((weak));
void vkn_drv_module_note(VkShaderModule m, const uint32_t *words, size_t n) __attribute__((weak));
void vkn_drv_module_forget(VkShaderModule m) __attribute__((weak));
int vkn_drv_pso_noout(VkShaderModule fs, uint32_t natt, VkPipelineColorBlendAttachmentState *att) __attribute__((weak));
void vkn_drv_cleared_ctx(int ctx) __attribute__((weak));
float vkn_drv_bias_scale(void) __attribute__((weak));
void vkn_drv_bias_note(void) __attribute__((weak));
static inline int vkn_drvw_lock(void) { return vkn_drv_lock ? vkn_drv_lock() : 0; }
static inline void vkn_drvw_unlock(int took) { if (took && vkn_drv_unlock) vkn_drv_unlock(took); }
static inline void vkn_drvw_note(VkShaderModule m, const uint32_t *w, size_t n) { if (vkn_drv_module_note) vkn_drv_module_note(m, w, n); }
static inline void vkn_drvw_forget(VkShaderModule m) { if (vkn_drv_module_forget) vkn_drv_module_forget(m); }
static inline void vkn_drvw_cleared(int ctx) { if (vkn_drv_cleared_ctx) vkn_drv_cleared_ctx(ctx); }
static inline float vkn_drvw_bias(void) { return vkn_drv_bias_scale ? vkn_drv_bias_scale() : 1.0f; }
// vkCreateShaderModule / vkCreateComputePipelines under the lock (the call sites of route B's own compute work)
static inline VkResult vkn_drvw_csm(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    const int lk = vkn_drvw_lock(); const VkResult r = vkCreateShaderModule(d, ci, a, m); vkn_drvw_unlock(lk); return r;
}
static inline VkResult vkn_drvw_ccp(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    const int lk = vkn_drvw_lock(); const VkResult r = vkCreateComputePipelines(d, c, n, ci, a, p); vkn_drvw_unlock(lk); return r;
}
#ifdef __cplusplus
}
#endif
#endif
