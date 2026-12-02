// [ETERNAL route B, roadmap 7.1 / 7.2 3.12] Modules for a device without shaderImageGatherExtended: the SPIR-V side (pure C, no Vulkan, no
// state; host tests use it alone). The driver side (the switch, the device decision, the census) is hle_etr_vkn_gext.c.
//
// Why. Every module of the pack declares OpCapability ImageGatherExtended (the translator puts it in all 3 607 of work/shaders-precise),
// but only five use what it enables: an OpImageGather with ConstOffsets (TAA 878e6df8b2c02192 and its kin 3aa511f1 / 5894d189 / ff5355ab,
// compute 99b547ba; the four corner depths at (-1,-1) (1,-1) (-1,1) (1,1)); none uses a non-constant Offset. Vulkan refuses a module
// declaring the capability on a device without the feature (VUID-VkShaderModuleCreateInfo-pCode-08740): PowerVR BXM-8-256 on its 1.15
// driver (KB gpu-powervr.md; the newer 1.615 driver has it) - the whole game, not only TAA, would not build there. Our own TAA module
// (hle_etr_vkn_taalite_taa.frag) reads the same corners the same way.
//
// What (exact - the same texels, the same values):
//   - OpCapability ImageGatherExtended is removed;
//   - an OpImageGather / OpImageDrefGather with ConstOffsets {o0, o1, o2, o3} becomes four gathers of the same image, coordinate and
//     component / reference with ConstOffset o_k (core Vulkan: ConstOffset on a gather needs no feature, within min/maxTexelGatherOffset as
//     ConstOffsets itself), and the result is (g0.w, g1.w, g2.w, g3.w): by the definition of textureGatherOffsets each texel is "texel i0j0
//     of the footprint of P + o_k", and component w of a gather is exactly that texel (x = i0j1, y = i1j1, z = i1j0, w = i0j0).
// Refused (the module is left as it was - the census names it): a non-constant Offset on any image instruction (it would need the size of
// the image), ConstOffsets whose value is not four constant ivec2, a sparse gather with ConstOffsets, image operands this pass does not
// know (MakeTexelAvailable / Visible, bits above ZeroExtend).
#ifndef DM_HLE_ETR_VKN_GEXT_SPV_H
#define DM_HLE_ETR_VKN_GEXT_SPV_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { ETR_GEXT_OK, ETR_GEXT_W_SPV, ETR_GEXT_W_OFFSET, ETR_GEXT_W_CONST, ETR_GEXT_W_SPARSE, ETR_GEXT_W_OPERANDS, ETR_GEXT_W_MEM, ETR_GEXT_W_N };
const char *etr_vkn_gext_why(int why);
typedef struct etr_vkn_gext_stats {
    int why;              // ETR_GEXT_* (0 = lowered or nothing to do)
    uint32_t why_op;      // the opcode of the refusal
    uint32_t cap;         // 1 = the module declared ImageGatherExtended
    uint32_t gathers;     // gathers with ConstOffsets lowered
    uint32_t const_one;   // gathers / samples with a single ConstOffset (core: left as they are)
} etr_vkn_gext_stats;
// 1 = the module needs the feature (declares the capability or uses Offset / ConstOffsets) - a cheap scan, no allocation.
int etr_vkn_gext_needs(const uint32_t *w, size_t n);
// The module without the capability. 0 = nothing to change (no capability, no use) or refused (st->why); n > 0 = *out (malloc'ed) holds
// the n words of the lowered module. st may be NULL.
size_t etr_vkn_gext_lower(const uint32_t *w, size_t n, uint32_t **out, etr_vkn_gext_stats *st);

#ifdef __cplusplus
}
#endif
#endif
