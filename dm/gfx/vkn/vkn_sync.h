// [ETERNAL route B] Package 2.5 (docs/NATIVE_PLAN_2026-11-25.md 3.4, 3.9; docs/native/ETR-MAP-3.md 6): pipeline barriers of our own
// driver. Shared core: no game addresses, no NVN, no translator. The game side (dm/host/hle_etr_vkn_rec_ops.c) turns the engine's
// NVN barrier bits into a dependency below and records it here.
//
// A dependency is written in synchronization2 terms (64-bit stage / access flags, VkPipelineStageFlags2 / VkAccessFlags2 values).
//   sync2 on   (the device enabled VK_KHR_synchronization2 / Vulkan 1.3 synchronization2 and vkn_sync_init got vkCmdPipelineBarrier2):
//              one vkCmdPipelineBarrier2 with one VkMemoryBarrier2, the flags as they are;
//   sync2 off  (stock Adreno and Mali drivers without the feature, plan 0 p.7 / 5): one vkCmdPipelineBarrier with one VkMemoryBarrier,
//              the flags folded into the Vulkan 1.0 ones (vkn_sync_fold: COPY / BLIT / CLEAR / RESOLVE -> TRANSFER, index and attribute
//              input -> VERTEX_INPUT, pre-rasterisation -> the vertex-pipeline shader stages, sampled / storage read -> SHADER_READ,
//              storage write -> SHADER_WRITE; an empty source scope -> TOP_OF_PIPE, an empty destination scope -> BOTTOM_OF_PIPE).
// Images are not transitioned here: images in our path stay in their common layouts (plan 3.8), render-target layouts are the pass
// module's (package 2.4), so a global memory barrier is all a game barrier needs.
#ifndef DM_VKN_SYNC_H
#define DM_VKN_SYNC_H
#include "vkn.h"
#ifdef __cplusplus
extern "C" {
#endif

// synchronization2 stage / access bits by value (the NDK headers have the types; the values are spelled out so the core does not depend
// on which header revision is installed). The ones below 2^32 equal their Vulkan 1.0 namesakes.
#define VKN_S2_TOP                  0x00000001ull
#define VKN_S2_DRAW_INDIRECT        0x00000002ull
#define VKN_S2_VERTEX_INPUT         0x00000004ull
#define VKN_S2_VERTEX_SHADER        0x00000008ull
#define VKN_S2_TESS_CONTROL         0x00000010ull
#define VKN_S2_TESS_EVAL            0x00000020ull
#define VKN_S2_GEOMETRY             0x00000040ull
#define VKN_S2_FRAGMENT_SHADER      0x00000080ull
#define VKN_S2_EARLY_TESTS          0x00000100ull
#define VKN_S2_LATE_TESTS           0x00000200ull
#define VKN_S2_COLOR_OUTPUT         0x00000400ull
#define VKN_S2_COMPUTE              0x00000800ull
#define VKN_S2_TRANSFER             0x00001000ull
#define VKN_S2_BOTTOM               0x00002000ull
#define VKN_S2_HOST                 0x00004000ull
#define VKN_S2_ALL_GRAPHICS         0x00008000ull
#define VKN_S2_ALL_COMMANDS         0x00010000ull
#define VKN_S2_COPY                 0x100000000ull
#define VKN_S2_RESOLVE              0x200000000ull
#define VKN_S2_BLIT                 0x400000000ull
#define VKN_S2_CLEAR                0x800000000ull
#define VKN_S2_INDEX_INPUT          0x1000000000ull
#define VKN_S2_ATTRIBUTE_INPUT      0x2000000000ull
#define VKN_S2_PRE_RASTER           0x4000000000ull

#define VKN_A2_INDIRECT_READ        0x00000001ull
#define VKN_A2_INDEX_READ           0x00000002ull
#define VKN_A2_ATTRIBUTE_READ       0x00000004ull
#define VKN_A2_UNIFORM_READ         0x00000008ull
#define VKN_A2_INPUT_ATT_READ       0x00000010ull
#define VKN_A2_SHADER_READ          0x00000020ull
#define VKN_A2_SHADER_WRITE         0x00000040ull
#define VKN_A2_COLOR_READ           0x00000080ull
#define VKN_A2_COLOR_WRITE          0x00000100ull
#define VKN_A2_DS_READ              0x00000200ull
#define VKN_A2_DS_WRITE             0x00000400ull
#define VKN_A2_TRANSFER_READ        0x00000800ull
#define VKN_A2_TRANSFER_WRITE       0x00001000ull
#define VKN_A2_HOST_READ            0x00002000ull
#define VKN_A2_HOST_WRITE           0x00004000ull
#define VKN_A2_MEMORY_READ          0x00008000ull
#define VKN_A2_MEMORY_WRITE         0x00010000ull
#define VKN_A2_SAMPLED_READ         0x100000000ull
#define VKN_A2_STORAGE_READ         0x200000000ull
#define VKN_A2_STORAGE_WRITE        0x400000000ull

typedef struct vkn_dep {
    uint64_t src_stage, dst_stage, src_access, dst_access;   // synchronization2 values
    uint32_t by_region;                                      // VK_DEPENDENCY_BY_REGION_BIT
} vkn_dep;

// Install time, after vkn_device() exists. barrier2: vkCmdPipelineBarrier2(KHR) of the device when it ENABLED synchronization2 (NULL =
// the Vulkan 1.0 path everywhere). geom / tess: the device enabled geometry / tessellation shaders (the shader-stage sets below
// include their stages only then: a stage of a disabled feature in a mask is invalid usage).
void vkn_sync_init(PFN_vkCmdPipelineBarrier2KHR barrier2, int geom, int tess);
int vkn_sync2(void);                 // 1 = recording through vkCmdPipelineBarrier2
uint64_t vkn_sync_shader_stages(void);   // vertex | (tess) | (geometry) | fragment | compute

// The Vulkan 1.0 form of a dependency (pure; tests). *src / *dst never 0.
void vkn_sync_fold(const vkn_dep *d, VkPipelineStageFlags *src, VkPipelineStageFlags *dst, VkAccessFlags *sa, VkAccessFlags *da);
// Records the dependency (outside a render pass: the caller made sure). Counted.
void vkn_cmd_dep(VkCommandBuffer cb, const vkn_dep *d);
// ALL_COMMANDS / MEMORY_WRITE -> ALL_COMMANDS / MEMORY_READ | MEMORY_WRITE (the bug-hunting barrier, DM_VK_NATIVE_BARRIER=2 / 3).
vkn_dep vkn_dep_full(void);
// Every write so far -> host reads (what the CPU may read after the submission's fence: plan 3.9; recorded at the end of a frame).
vkn_dep vkn_dep_host(void);

typedef struct vkn_sync_stats { uint64_t deps, deps2, deps1, full, host; } vkn_sync_stats;
void vkn_sync_stats_get(vkn_sync_stats *s);

#ifdef __cplusplus
}
#endif
#endif
