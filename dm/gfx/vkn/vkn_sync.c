// [ETERNAL route B] Package 2.5: pipeline barriers of our own driver (vkn_sync.h).
#include "vkn_sync.h"
#include <stdatomic.h>
#include <string.h>

static PFN_vkCmdPipelineBarrier2KHR g_b2;
static uint64_t g_shader = VKN_S2_VERTEX_SHADER | VKN_S2_FRAGMENT_SHADER | VKN_S2_COMPUTE;
static _Atomic uint64_t c_deps, c_deps2, c_deps1, c_full, c_host;

void vkn_sync_init(PFN_vkCmdPipelineBarrier2KHR barrier2, int geom, int tess) {
    g_b2 = barrier2;
    g_shader = VKN_S2_VERTEX_SHADER | VKN_S2_FRAGMENT_SHADER | VKN_S2_COMPUTE | (geom ? VKN_S2_GEOMETRY : 0) | (tess ? VKN_S2_TESS_CONTROL | VKN_S2_TESS_EVAL : 0);
}
int vkn_sync2(void) { return g_b2 != NULL; }
uint64_t vkn_sync_shader_stages(void) { return g_shader; }

static VkPipelineStageFlags fold_stage(uint64_t s) {
    uint64_t r = s & 0xffffffffull;
    if (s & (VKN_S2_COPY | VKN_S2_RESOLVE | VKN_S2_BLIT | VKN_S2_CLEAR)) r |= VKN_S2_TRANSFER;
    if (s & (VKN_S2_INDEX_INPUT | VKN_S2_ATTRIBUTE_INPUT)) r |= VKN_S2_VERTEX_INPUT;
    if (s & VKN_S2_PRE_RASTER) r |= g_shader & (VKN_S2_VERTEX_SHADER | VKN_S2_TESS_CONTROL | VKN_S2_TESS_EVAL | VKN_S2_GEOMETRY);
    return (VkPipelineStageFlags)r;
}
static VkAccessFlags fold_access(uint64_t a) {
    uint64_t r = a & 0xffffffffull;
    if (a & (VKN_A2_SAMPLED_READ | VKN_A2_STORAGE_READ)) r |= VKN_A2_SHADER_READ;
    if (a & VKN_A2_STORAGE_WRITE) r |= VKN_A2_SHADER_WRITE;
    return (VkAccessFlags)r;
}
void vkn_sync_fold(const vkn_dep *d, VkPipelineStageFlags *src, VkPipelineStageFlags *dst, VkAccessFlags *sa, VkAccessFlags *da) {
    *src = fold_stage(d->src_stage); *dst = fold_stage(d->dst_stage);
    *sa = fold_access(d->src_access); *da = fold_access(d->dst_access);
    if (!*src) { *src = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT; *sa = 0; }       // (no stage, no access it could make available)
    if (!*dst) { *dst = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT; *da = 0; }
}
void vkn_cmd_dep(VkCommandBuffer cb, const vkn_dep *d) {
    if (!cb || !d) return;
    atomic_fetch_add_explicit(&c_deps, 1, memory_order_relaxed);
    if (g_b2) {
        VkMemoryBarrier2 mb; memset(&mb, 0, sizeof mb);
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        mb.srcStageMask = d->src_stage ? d->src_stage : VKN_S2_TOP; mb.dstStageMask = d->dst_stage ? d->dst_stage : VKN_S2_BOTTOM;
        mb.srcAccessMask = d->src_stage ? d->src_access : 0; mb.dstAccessMask = d->dst_stage ? d->dst_access : 0;
        VkDependencyInfo di; memset(&di, 0, sizeof di);
        di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO; di.dependencyFlags = d->by_region ? VK_DEPENDENCY_BY_REGION_BIT : 0;
        di.memoryBarrierCount = 1; di.pMemoryBarriers = &mb;
        g_b2(cb, &di);
        atomic_fetch_add_explicit(&c_deps2, 1, memory_order_relaxed);
        return;
    }
    VkPipelineStageFlags s, t; VkAccessFlags sa, da;
    vkn_sync_fold(d, &s, &t, &sa, &da);
    const VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da};
    vkCmdPipelineBarrier(cb, s, t, d->by_region ? VK_DEPENDENCY_BY_REGION_BIT : 0, 1, &mb, 0, NULL, 0, NULL);
    atomic_fetch_add_explicit(&c_deps1, 1, memory_order_relaxed);
}
vkn_dep vkn_dep_full(void) {
    atomic_fetch_add_explicit(&c_full, 1, memory_order_relaxed);
    return (vkn_dep){VKN_S2_ALL_COMMANDS, VKN_S2_ALL_COMMANDS, VKN_A2_MEMORY_WRITE, VKN_A2_MEMORY_READ | VKN_A2_MEMORY_WRITE, 0};
}
vkn_dep vkn_dep_host(void) {
    atomic_fetch_add_explicit(&c_host, 1, memory_order_relaxed);
    return (vkn_dep){VKN_S2_ALL_COMMANDS, VKN_S2_HOST, VKN_A2_MEMORY_WRITE, VKN_A2_HOST_READ, 0};
}
void vkn_sync_stats_get(vkn_sync_stats *s) {
    s->deps = atomic_load(&c_deps); s->deps2 = atomic_load(&c_deps2); s->deps1 = atomic_load(&c_deps1); s->full = atomic_load(&c_full); s->host = atomic_load(&c_host);
}
