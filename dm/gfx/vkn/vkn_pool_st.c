// [ETERNAL route B 2.11] The second-buffer self-test of pool memory (docs/NATIVE_PLAN_2026-11-25.md stage 2 row 2.11; KB ADR-09). Shared
// core: no game addresses (vkn_pool.c calls it from vkn_pool_selftest_type at DM_VK_NATIVE_POOL_SELFTEST=3, the default).
//
// Why. The squares of the old path on Turnip / KGSL (fast20-fast23): our pool memory, allocated as KGSL's own GPU memory, was written by the
// CPU through the pool mapping and read by the GPU through a SECOND VkBuffer over the same VkDeviceMemory (the old path's zero-copy adopted
// our chunks); the GPU saw scattered stale data. The same memory allocated exportable as a dma-buf drew clean. The boot self-test of 1.3
// ("CPU writes -> vkCmdCopyBuffer through the pool's OWN buffer -> read back") passed on the broken memory, so it cannot catch this class.
// This test does what the broken path did, on every memory type a pool use picks, before any pool is made:
//   - a second VkBuffer bound at an offset inside the test allocation (as the zero-copy binds a 64 MB chunk at its offset in our memory;
//     the usage set of the old path's chunk buffers, the dma-buf handle type when the memory is exportable, as the spec asks);
//   - rounds: the CPU writes a new pattern through the mapping (flushed when the type is not coherent), then ONE submit: vkCmdCopyBuffer
//     of the region through one buffer and a compute shader (vkn_pool_st.comp) reading the same bytes as a UNIFORM block (16 KB) and a
//     STORAGE buffer (48 KB) through the other, both into a coherent read-back buffer; odd rounds swap the two buffers, so every path
//     (copy / uniform / storage x own / second buffer) reads data the CPU rewrote after the other buffer had cached the previous round;
//   - the CPU compares; the first mismatch names the path and the round.
// A type whose second buffer cannot be bound (memory type bits, alignment) is tested through its own buffer only (said in the note).
#if defined(DM_GAME_DOS2) || defined(DM_VKN_CORE)
#include "vkn_pool.h"
#include "vkn_drvw.h"   // [4.3 27.11] DM_GFX_PIPE_SERIAL: modules / compute pipelines under the creation lock (hle_etr_vkn_drv.c; weak)
#include <stdio.h>
#include <string.h>

static const uint32_t k_spv[] = {
#include "vkn_pool_st.inc"
};
const uint32_t *vkn_pool_st_spv(size_t *words) { if (words) *words = sizeof k_spv / 4; return k_spv; }

enum { NU = 4096, NS = 12288, REGION = (NU + NS) * 4, GROUPS = NS / 64 };
_Static_assert(REGION == 65536, "the test region is 64 KB: 16 KB uniform block + 48 KB storage buffer");
static uint32_t pat(uint32_t i, uint32_t round) { return (i * 0x9e3779b1u) ^ (round * 0x85ebca6bu) ^ 0x5bd1e995u; }

typedef struct { VkBuffer alias, rb; VkDeviceMemory rbm; void *rcpu; VkShaderModule mod; VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline pipe; VkDescriptorPool dp; VkDescriptorSet set[2]; } st_obj;
static void st_free(const vkn_dev *d, st_obj *o) {
    if (o->pipe) vkDestroyPipeline(d->dev, o->pipe, NULL);
    if (o->dp) vkDestroyDescriptorPool(d->dev, o->dp, NULL);
    if (o->pl) vkDestroyPipelineLayout(d->dev, o->pl, NULL);
    if (o->dsl) vkDestroyDescriptorSetLayout(d->dev, o->dsl, NULL);
    if (o->mod) vkDestroyShaderModule(d->dev, o->mod, NULL);
    if (o->rcpu) vkUnmapMemory(d->dev, o->rbm);
    if (o->rb) vkDestroyBuffer(d->dev, o->rb, NULL);
    if (o->rbm) vkFreeMemory(d->dev, o->rbm, NULL);
    if (o->alias) vkDestroyBuffer(d->dev, o->alias, NULL);
}

int vkn_pool_alias_test(VkBuffer own, VkDeviceMemory mem, uint64_t at, uint8_t *cpu, uint32_t type, int coherent, int exportable, uint32_t rounds,
                        char *note, size_t note_n, const char **why) {
    const vkn_dev *d = vkn_device(); *why = NULL; if (note && note_n) note[0] = 0;
    if (!d) { *why = "no device"; return -1; }
    if (rounds < 2) rounds = 2;
    st_obj o; memset(&o, 0, sizeof o);
    const char *w = NULL; int has_alias = 0;
    // the second buffer over the test region (usage = what the old path's zero-copy chunk buffers carry)
    const VkExternalMemoryBufferCreateInfo xb = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkBufferCreateInfo ai = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = exportable ? &xb : NULL, .size = REGION, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                   .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
                                            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                            VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT};
    if (vkCreateBuffer(d->dev, &ai, NULL, &o.alias) != VK_SUCCESS) { o.alias = VK_NULL_HANDLE; if (note) snprintf(note, note_n, "second buffer refused: own buffer only"); }
    else {
        VkMemoryRequirements r; vkGetBufferMemoryRequirements(d->dev, o.alias, &r);
        if (!(r.memoryTypeBits >> type & 1) || (r.alignment > 1 && at % r.alignment)) { if (note) snprintf(note, note_n, "second buffer cannot be bound here (type bits %#x, alignment %llu): own buffer only", r.memoryTypeBits, (unsigned long long)r.alignment); }
        else if (vkBindBufferMemory(d->dev, o.alias, mem, at) != VK_SUCCESS) { if (note) snprintf(note, note_n, "second buffer bind refused: own buffer only"); }
        else has_alias = 1;
    }
    // the read-back buffer: [0, 64K) the shader's output (uniform words, then storage words), [64K, 128K) the copy
    {
        const VkBufferCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 2 * REGION, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
        if (vkCreateBuffer(d->dev, &ri, NULL, &o.rb) != VK_SUCCESS) { o.rb = VK_NULL_HANDLE; w = "no read-back buffer"; goto out; }
        VkMemoryRequirements rr; vkGetBufferMemoryRequirements(d->dev, o.rb, &rr);
        const int rt = vkn_mem_type(rr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        const VkMemoryAllocateInfo rai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rr.size, .memoryTypeIndex = (uint32_t)(rt < 0 ? 0 : rt)};
        if (rt < 0 || vkAllocateMemory(d->dev, &rai, NULL, &o.rbm) != VK_SUCCESS) { o.rbm = VK_NULL_HANDLE; w = "no read-back memory"; goto out; }
        if (vkBindBufferMemory(d->dev, o.rb, o.rbm, 0) != VK_SUCCESS || vkMapMemory(d->dev, o.rbm, 0, VK_WHOLE_SIZE, 0, &o.rcpu) != VK_SUCCESS || !o.rcpu) { o.rcpu = NULL; w = "read-back map failed"; goto out; }
    }
    // the compute pipeline
    {
        const VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof k_spv, .pCode = k_spv};
        const VkDescriptorSetLayoutBinding lb[3] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                                    {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
        const VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = lb};
        const VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
        if (vkn_drvw_csm(d->dev, &mi, NULL, &o.mod) != VK_SUCCESS) { o.mod = VK_NULL_HANDLE; w = "shader module refused"; goto out; }
        if (vkCreateDescriptorSetLayout(d->dev, &li, NULL, &o.dsl) != VK_SUCCESS) { o.dsl = VK_NULL_HANDLE; w = "set layout refused"; goto out; }
        const VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &o.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
        if (vkCreatePipelineLayout(d->dev, &pi, NULL, &o.pl) != VK_SUCCESS) { o.pl = VK_NULL_HANDLE; w = "pipeline layout refused"; goto out; }
        VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = o.pl};
        ci.stage = (VkPipelineShaderStageCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = o.mod, .pName = "main"};
        if (vkn_drvw_ccp(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &o.pipe) != VK_SUCCESS || !o.pipe) { o.pipe = VK_NULL_HANDLE; w = "compute pipeline refused"; goto out; }
        const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4}};
        const VkDescriptorPoolCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 2, .poolSizeCount = 2, .pPoolSizes = ps};
        if (vkCreateDescriptorPool(d->dev, &dci, NULL, &o.dp) != VK_SUCCESS) { o.dp = VK_NULL_HANDLE; w = "descriptor pool refused"; goto out; }
        const VkDescriptorSetLayout l2[2] = {o.dsl, o.dsl};
        const VkDescriptorSetAllocateInfo sa = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = o.dp, .descriptorSetCount = 2, .pSetLayouts = l2};
        if (vkAllocateDescriptorSets(d->dev, &sa, o.set) != VK_SUCCESS) { w = "descriptor sets refused"; goto out; }
        // set 0 reads through the pool's own buffer (the region at `at` of it), set 1 through the second buffer (region at 0 of it)
        VkDescriptorBufferInfo bi[6]; VkWriteDescriptorSet wr[6];
        for (int k = 0; k < 2; k++) {
            const VkBuffer b = k && has_alias ? o.alias : own; const uint64_t base = k && has_alias ? 0 : at;
            bi[3 * k] = (VkDescriptorBufferInfo){b, base, NU * 4}; bi[3 * k + 1] = (VkDescriptorBufferInfo){b, base + NU * 4, NS * 4}; bi[3 * k + 2] = (VkDescriptorBufferInfo){o.rb, 0, REGION};
            for (int j = 0; j < 3; j++) wr[3 * k + j] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = o.set[k], .dstBinding = (uint32_t)j, .descriptorCount = 1,
                                                                             .descriptorType = j ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi[3 * k + j]};
        }
        vkUpdateDescriptorSets(d->dev, 6, wr, 0, NULL);
    }
    for (uint32_t round = 0; round < rounds && !w; round++) {
        // odd rounds: copy through the own buffer, shader through the second one; even rounds the other way round
        const int shader_alias = (round & 1) && has_alias, copy_alias = !(round & 1) && has_alias;
        volatile uint32_t *c = (volatile uint32_t *)cpu;
        for (uint32_t i = 0; i < REGION / 4; i++) c[i] = pat(i, round);
        const VkMappedMemoryRange mr = {.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = mem, .offset = 0, .size = VK_WHOLE_SIZE};
        if (!coherent) vkFlushMappedMemoryRanges(d->dev, 1, &mr);
        memset(o.rcpu, 0xcd, 2 * REGION);
        VkCommandBuffer cb = vkn_once_begin();
        if (!cb) { w = "no command buffer"; break; }
        const VkBufferCopy bc = {copy_alias ? 0 : at, REGION, REGION};
        vkCmdCopyBuffer(cb, copy_alias ? o.alias : own, o.rb, 1, &bc);
        const uint32_t pc[2] = {NU, NS};
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, o.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, o.pl, 0, 1, &o.set[shader_alias], 0, NULL);
        vkCmdPushConstants(cb, o.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, pc);
        vkCmdDispatch(cb, GROUPS, 1, 1);
        const VkMemoryBarrier hb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, NULL, 0, NULL);
        if (vkn_once_end(cb)) { w = "submit or wait failed"; break; }
        const volatile uint32_t *g = (const volatile uint32_t *)o.rcpu;
        static char wb[160];
        for (uint32_t i = 0; i < NU && !w; i++) if (g[i] != pat(i, round)) {
            snprintf(wb, sizeof wb, "round %u: a uniform block read through the %s buffer saw stale CPU writes (word %u: %#x, wrote %#x)", round, shader_alias ? "SECOND" : "pool's own", i, g[i], pat(i, round)); w = wb; }
        for (uint32_t i = 0; i < NS && !w; i++) if (g[NU + i] != pat(NU + i, round)) {
            snprintf(wb, sizeof wb, "round %u: a storage buffer read through the %s buffer saw stale CPU writes (word %u: %#x, wrote %#x)", round, shader_alias ? "SECOND" : "pool's own", i, g[NU + i], pat(NU + i, round)); w = wb; }
        for (uint32_t i = 0; i < REGION / 4 && !w; i++) if (g[REGION / 4 + i] != pat(i, round)) {
            snprintf(wb, sizeof wb, "round %u: a copy through the %s buffer read stale CPU writes (word %u: %#x, wrote %#x)", round, copy_alias ? "SECOND" : "pool's own", i, g[REGION / 4 + i], pat(i, round)); w = wb; }
    }
out:
    st_free(d, &o);
    *why = w;
    return w ? -1 : has_alias ? 0 : 1;
}
#endif
