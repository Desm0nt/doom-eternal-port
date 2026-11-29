// [ETERNAL route B] Host test of package 3.15б (dm/host/hle_etr_vkn_ncull.c + hle_etr_vkn_ncull_ref.cpp): our compute cull for the
// shading pass. x86 Linux (WSL g++), plain / ASan + UBSan / TSan (dm/host/tests/etr_vkn_test.sh).
//   pure     format codes, the GS word's slot by family, the loader's fwd_direct decision, the stride word, the s1 run base, the GS's tests on
//            hand-made triangles, the reference rasteriser (top-left rule), the compaction model;
//   layout   the kernel's SPIR-V (hle_etr_vkn_ncull_comp.inc): no Int64 capability; the Packet / push-constant member offsets = the C structs;
//   engine   the module on a fake device whose device addresses ARE host pointers: every vkCmdDispatch runs a CPU emulation of the kernel
//            (hle_etr_vkn_ncull.comp line by line, with the reference vertex shader) over the packet table the engine built. Synthetic
//            pre-pass packets of the decompiled VS 2d648f247a14270d (the old host check's camera: three lenses, rotations, per-packet offsets;
//            c1 from work/shaders-live65k when present) with u16 / u32 lists, odd and even firstIndex, two packets in one slot, back-face on /
//            off / mirrored; the records and s1 the "GPU" wrote are then consumed as vkCmdDrawIndexedIndirect would (count, firstIndex)
//            and compared, as sets of triangles per slot, with an independent reference (the reference VS + tests on the raw inputs);
//            every culled triangle goes through the reference rasteriser on its clip-space positions (viewport 1280 x 720): no pixel centre
//            may be covered (off-screen / back-facing under the word / small). Identity packets (unknown VS, instanced stream, vertex buffer
//            without an address), the index-list copy, lost packets (record without an address), the word 0 skip, the flush reasons (pass
//            end hook, before an indirect draw), a recording ended without a dispatch, part reuse across a ring of two command buffers;
//   verify   mode 2: the sampled packets checked at the part's reuse (0 mismatches), and a flipped bit is found.
#include <cmath>
#include <pthread.h>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <array>
#include <vector>
#include <string>
#include <algorithm>
#include <vulkan/vulkan.h>
extern "C" {
#include "../hle_etr_vkn_ncull.h"
#include "../hle_etr_vkn_ctx.h"
#include "../../gfx/vkn/vkn.h"
}
static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

static const uint32_t k_spv[] = {
#include "../hle_etr_vkn_ncull_comp.inc"
};

// ---------------------------------------------------------------- the fake device
static uint8_t *g_arena; static const uint64_t ARENA = 64u << 20;   // "guest memory": one pool buffer, device address = host address
static VkBuffer const POOLBUF = (VkBuffer)(uintptr_t)0x1000;
static vkn_dev g_dev;
static void (*g_after)(VkCommandBuffer, uint32_t);
static uint64_t g_frame = 10;
static int g_flip_one;   // the emulated kernel flips the visibility of one sampled triangle (verify must see it)
static uint64_t g_disp, g_barriers, g_binds;
extern "C" {
void etr_vkn_ncull_test_cfg(int tests, int min, int par, int bar);   // [cullperf 29.11]
int dm_vk_bda_vkn = 1;
const vkn_dev *vkn_device(void) { return &g_dev; }
int vkn_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags prefer) { (void)bits; (void)want; (void)prefer; return 0; }
VkShaderModule vkn_module_create(const uint32_t *w, size_t n) { return n > 5 && w[0] == 0x07230203u ? (VkShaderModule)(uintptr_t)0x77 : VK_NULL_HANDLE; }
uint64_t vkn_frame(void) { return g_frame; }
uint64_t vkn_pool_map_gen(void) { return 1; }
void vkn_rp_set_after_hook(void (*fn)(VkCommandBuffer, uint32_t)) { g_after = fn; }
// [3.15б fix 27.11] a virtual pool's s1: [g_sp_lo, g_sp_mid) on the arena, [g_sp_mid, g_sp_hi) on another physical buffer at g_sp_off (pages
// of one guest range in two physical runs; the guest bytes there are not what the GPU sees)
static uint64_t g_sp_lo, g_sp_mid, g_sp_hi, g_sp_off; static VkBuffer g_sp_buf;
int etr_vkn_pool_piece(const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off, uint64_t *len) {
    const uint8_t *p = (const uint8_t *)cpu;
    if (g_sp_hi && (uint64_t)(uintptr_t)p >= g_sp_lo && (uint64_t)(uintptr_t)p < g_sp_hi) {
        const uint64_t a = (uint64_t)(uintptr_t)p, end = a < g_sp_mid ? g_sp_mid : g_sp_hi;
        if (a < g_sp_mid) { *buf = POOLBUF; *off = (uint64_t)(p - g_arena); } else { *buf = g_sp_buf; *off = g_sp_off + (a - g_sp_mid); }
        *len = end - a < n ? end - a : n; return 0;
    }
    if (p < g_arena || p + n > g_arena + ARENA) return -1;
    *buf = POOLBUF; *off = (uint64_t)(p - g_arena); const uint64_t rem = (uint64_t)(g_arena + ARENA - p); *len = rem < n ? rem : n; return 0;   // [3.15б fix 27.11] as etr_vkn_pool_piece: at most n
}
int etr_vkn_tricull_records(void) { return 0; }   // fwd_direct not applied: the records are read
static int g_comp_reset;
void etr_vkn_comp_new_recording(int ctx) { (void)ctx; g_comp_reset++; }
uint64_t etr_vkn_frame_presents(void) { return g_frame; }
VkFormat vkn_pso_vk_vertex_format(uint32_t f) { return f == 1 ? VK_FORMAT_R32G32B32A32_SFLOAT : f == 2 ? VK_FORMAT_R32G32B32_SFLOAT : f == 3 ? VK_FORMAT_R16G16B16A16_SFLOAT : f == 4 ? VK_FORMAT_R16G16B16_UNORM : VK_FORMAT_UNDEFINED; }
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice, VkPhysicalDeviceProperties2 *p) {
    VkPhysicalDeviceSubgroupProperties *s = (VkPhysicalDeviceSubgroupProperties *)p->pNext;
    s->subgroupSize = 64; s->supportedStages = VK_SHADER_STAGE_COMPUTE_BIT; s->supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT;
}
struct FakeBuf { uint64_t size; uint8_t *mem; };
VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(VkDevice, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *, VkBuffer *b) { *b = (VkBuffer)(uintptr_t)new FakeBuf{ci->size, nullptr}; return VK_SUCCESS; }
VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice, VkBuffer b, const VkAllocationCallbacks *) { delete (FakeBuf *)(uintptr_t)b; }
VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements(VkDevice, VkBuffer b, VkMemoryRequirements *r) { r->size = ((FakeBuf *)(uintptr_t)b)->size; r->alignment = 256; r->memoryTypeBits = 1; }
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *, VkDeviceMemory *m) { *m = (VkDeviceMemory)(uintptr_t)calloc(1, ai->allocationSize); return VK_SUCCESS; }
VKAPI_ATTR void VKAPI_CALL vkFreeMemory(VkDevice, VkDeviceMemory m, const VkAllocationCallbacks *) { free((void *)(uintptr_t)m); }
VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory(VkDevice, VkBuffer b, VkDeviceMemory m, VkDeviceSize) { ((FakeBuf *)(uintptr_t)b)->mem = (uint8_t *)(uintptr_t)m; return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory(VkDevice, VkDeviceMemory m, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void **p) { *p = (void *)(uintptr_t)m; return VK_SUCCESS; }
static VKAPI_ATTR VkDeviceAddress VKAPI_CALL fake_bda(VkDevice, const VkBufferDeviceAddressInfo *i) {
    if (i->buffer == POOLBUF) return (VkDeviceAddress)(uintptr_t)g_arena;
    return (VkDeviceAddress)(uintptr_t)((FakeBuf *)(uintptr_t)i->buffer)->mem;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice, const char *n) { return !strcmp(n, "vkGetBufferDeviceAddress") ? (PFN_vkVoidFunction)fake_bda : nullptr; }
VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineLayout(VkDevice, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *, VkPipelineLayout *l) {
    if (ci->pushConstantRangeCount != 1 || ci->pPushConstantRanges[0].size != 32) return VK_ERROR_INITIALIZATION_FAILED;
    *l = (VkPipelineLayout)(uintptr_t)0x88; return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateComputePipelines(VkDevice, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo *, const VkAllocationCallbacks *, VkPipeline *p) { *p = (VkPipeline)(uintptr_t)0x99; return VK_SUCCESS; }
VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(VkDevice, VkShaderModule, const VkAllocationCallbacks *) {}
VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags, uint32_t, const VkMemoryBarrier *, uint32_t, const VkBufferMemoryBarrier *, uint32_t, const VkImageMemoryBarrier *) { g_barriers++; }
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint bp, VkPipeline p) { if (bp == VK_PIPELINE_BIND_POINT_COMPUTE && p) g_binds++; }
static etr_vkn_ncull_push g_push;
VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags, uint32_t off, uint32_t n, const void *v) { if (!off && n == sizeof g_push) memcpy(&g_push, v, n); }
VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer, uint32_t x, uint32_t, uint32_t);
static uint64_t g_copies;
static uint8_t *fake_mem(VkBuffer b) { return b == POOLBUF ? g_arena : ((FakeBuf *)(uintptr_t)b)->mem; }
VKAPI_ATTR void VKAPI_CALL vkCmdCopyBuffer(VkCommandBuffer, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r) {   // [3.15б fix 27.11] verify's list copies
    for (uint32_t i = 0; i < n; i++) { memcpy(fake_mem(d) + r[i].dstOffset, fake_mem(s) + r[i].srcOffset, r[i].size); g_copies++; }
}
}

// ---------------------------------------------------------------- the kernel on the CPU (hle_etr_vkn_ncull.comp, line by line)
static uint32_t ld(uint64_t a) { uint32_t w; memcpy(&w, (const void *)(uintptr_t)a, 4); return w; }
static uint32_t index_at(uint64_t base, uint32_t i, uint32_t it) {
    const uint64_t a = base + ((uint64_t)i << it); const uint32_t w = ld(a & ~3ull), sh = (uint32_t)(a & 3) * 8;
    return it == 2 ? w : it == 1 ? (w >> sh) & 0xffffu : (w >> sh) & 0xffu;
}
static uint64_t g_emul_tris;
static int g_drop_store;   // [3.15б fix 27.11] the emulated kernel counts the runs of sampled packets but stores nothing (the phone's failure: verify must see it)
VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer, uint32_t nwg, uint32_t, uint32_t) {
    g_disp++;
    for (uint32_t g = 0; g < nwg; g++) {
        uint32_t wg[2]; memcpy(wg, (const void *)(uintptr_t)(g_push.wgmap + (uint64_t)g * 8), 8);
        etr_vkn_ncull_packet p; memcpy(&p, (const void *)(uintptr_t)(g_push.packets + (uint64_t)wg[0] * 72), 72);
        const uint32_t it = p.flags & 3u, kind = (p.flags >> 4) & 15u, fmt = (p.flags >> 8) & 255u, stride = p.stride & 255u, nvtx = p.stride >> 8;
        uint8_t vis[ETR_NC_WG] = {0}; uint16_t ix[ETR_NC_WG * 3]; uint32_t n = 0, cnt[5] = {0};
        if (kind) { const uint32_t nb = (p.flags >> 16) & 255u; CHECK(nb > 0 && nb <= 64); }   // [3.15б finish] the rows the kernel loads into shared memory
        for (uint32_t tid = 0; tid < ETR_NC_WG; tid++) {
            const uint32_t tri = wg[1] + tid; if (tri >= p.tri_count) break;
            n++; cnt[0]++; g_emul_tris++;
            int v[3]; for (int k = 0; k < 3; k++) { v[k] = (int)index_at(p.idx, tri * 3 + (uint32_t)k, it) + p.base_vertex; ix[tid * 3 + k] = (uint16_t)((uint32_t)v[k] & 0xffffu); }
            int cls = ETR_NC_T_VISIBLE;
            const bool inside = nvtx == 0 || ((uint32_t)v[0] < nvtx && (uint32_t)v[1] < nvtx && (uint32_t)v[2] < nvtx);
            if (kind && g_push.tests && inside) {
                float a[3][4]; for (int k = 0; k < 3; k++) etr_vkn_ncull_ref_fetch((const uint8_t *)(uintptr_t)(p.vtx + (uint64_t)(uint32_t)v[k] * stride), fmt, a[k]);
                cls = etr_vkn_ncull_kern_classify((int)kind, (const float *)(uintptr_t)p.consts, a, v, p.cull_word, g_push.tests, nullptr);   // [3.15б finish] the kernel's path: leaves + epilogue
            }
            vis[tid] = cls == ETR_NC_T_VISIBLE;
            if (g_flip_one && p.verify && kind && inside) {   // (a triangle away from any rounding threshold)
                float a[3][4]; for (int k = 0; k < 3; k++) etr_vkn_ncull_ref_fetch((const uint8_t *)(uintptr_t)(p.vtx + (uint64_t)(uint32_t)v[k] * stride), fmt, a[k]);
                etr_vkn_ncull_dbg d; etr_vkn_ncull_kern_classify((int)kind, (const float *)(uintptr_t)p.consts, a, v, p.cull_word, 7, &d);
                if (!etr_vkn_ncull_near(d.xy)) { vis[tid] = !vis[tid]; g_flip_one = 0; }
            }
            if (cls) cnt[1 + cls]++;
            if (vis[tid] && p.verify) { uint32_t *b = (uint32_t *)(uintptr_t)(p.verify + (uint64_t)(tri >> 5) * 4); *b |= 1u << (tri & 31); }
        }
        uint32_t kept = 0; for (uint32_t t = 0; t < n; t++) kept += vis[t];
        if (g_push.stats) { uint32_t *s = (uint32_t *)(uintptr_t)g_push.stats; s[0] += cnt[0]; s[1] += kept; s[2] += cnt[2]; s[3] += cnt[3]; s[4] += cnt[4]; }
        uint32_t *rec = (uint32_t *)(uintptr_t)p.rec;
        uint32_t rw[5]; memcpy(rw, rec, 20);
        etr_vkn_ncull_model_append(rw, (uint16_t *)(uintptr_t)p.s1, g_drop_store && p.verify ? 0u : p.s1_slots, ix, vis, n);
        memcpy(rec, rw, 4);   // (word 0 only, as the kernel's atomic add)
    }
}

// ---------------------------------------------------------------- pure
static void t_pure() {
    CHECK_EQ(etr_vkn_ncull_fmt_code(VK_FORMAT_R32G32B32A32_SFLOAT), ETR_NC_F_RGBA32F); CHECK_EQ(etr_vkn_ncull_fmt_code(VK_FORMAT_R16G16B16A16_SNORM), ETR_NC_F_RGBA16_SNORM);
    CHECK_EQ(etr_vkn_ncull_fmt_code(VK_FORMAT_B8G8R8A8_UNORM), 0); CHECK_EQ(etr_vkn_ncull_fmt_bytes(ETR_NC_F_RGB16F), 6); CHECK_EQ(etr_vkn_ncull_fmt_bytes(ETR_NC_F_RGB16_UNORM), 6); CHECK_EQ(etr_vkn_ncull_fmt_bytes(ETR_NC_F_RGB16_SNORM), 6); CHECK_EQ(etr_vkn_ncull_fmt_bytes(ETR_NC_F_RGB32F), 12);
    const uint32_t plain[1] = {1}, probe[2] = {1, 0};
    CHECK_EQ(etr_vkn_ncull_word_slot(plain, 1), 1); CHECK_EQ(etr_vkn_ncull_word_slot(probe, 2), 0); CHECK_EQ(etr_vkn_ncull_word_slot(nullptr, 0), 1);
    CHECK_EQ(etr_vkn_ncull_loader_skip("1", nullptr), 0); CHECK_EQ(etr_vkn_ncull_loader_skip("1", "1"), 1); CHECK_EQ(etr_vkn_ncull_loader_skip("1", "2"), 1);
    CHECK_EQ(etr_vkn_ncull_loader_skip("1", "0"), 0); CHECK_EQ(etr_vkn_ncull_loader_skip("2", nullptr), 0); CHECK_EQ(etr_vkn_ncull_loader_skip("0", "1"), 0);
    CHECK_EQ(etr_vkn_ncull_loader_skip(nullptr, "1"), 0); CHECK_EQ(etr_vkn_ncull_loader_skip("1", ""), 0); CHECK_EQ(etr_vkn_ncull_loader_skip("1", "3"), 0);
    CHECK_EQ(etr_vkn_ncull_stride_word(16, 1600, 0, 16), 16u | 100u << 8); CHECK_EQ(etr_vkn_ncull_stride_word(16, 1599, 0, 16), 16u | 99u << 8);
    CHECK_EQ(etr_vkn_ncull_stride_word(12, 1200, 4, 8), 12u | 100u << 8); CHECK_EQ(etr_vkn_ncull_stride_word(17, 1000, 0, 8), 0); CHECK_EQ(etr_vkn_ncull_stride_word(6, 600, 0, 6), 6u | 100u << 8); CHECK_EQ(etr_vkn_ncull_stride_word(6, 600, 0, 8), 6u | 99u << 8); CHECK_EQ(etr_vkn_ncull_stride_word(16, 8, 0, 16), 0);
    etr_vkn_ncull_packet p{};
    CHECK_EQ(etr_vkn_ncull_packet_s1(&p, 0x10000 + 1000 * 2, 4000, 1001, 1u << 20), 0); CHECK_EQ(p.s1, 0x10000); CHECK_EQ(p.s1_slots, 1000 + 2000);
    CHECK_EQ(etr_vkn_ncull_packet_s1(&p, 0x10000 + 1000 * 2, 1u << 30, 1000, 4000), 0); CHECK_EQ(p.s1_slots, 2000);   // (bounded by the bound range)
    CHECK_EQ(etr_vkn_ncull_packet_s1(&p, 0, 4000, 0, 4000), -1); CHECK_EQ(etr_vkn_ncull_packet_s1(&p, 0x1000, 4000, 5000, 4000), -1);
    // the GS's tests
    const int oc_in[3] = {0, 0, 0}, oc_left[3] = {1, 1 | 4, 1}, oc_behind[3] = {64, 0, 0}, oc_split[3] = {1, 2, 0};
    const float big_ccw[6] = {10, 10, 100, 10, 10, 100}, big_cw[6] = {10, 10, 10, 100, 100, 10}, tiny[6] = {10.6f, 10.6f, 10.9f, 10.6f, 10.6f, 10.9f};
    CHECK_EQ(etr_vkn_ncull_tests(oc_left, big_ccw, 0, 7), ETR_NC_T_FRUSTUM); CHECK_EQ(etr_vkn_ncull_tests(oc_left, big_ccw, 0, 6), ETR_NC_T_VISIBLE);
    CHECK_EQ(etr_vkn_ncull_tests(oc_split, big_ccw, 0, 7), ETR_NC_T_VISIBLE);   // outside two different planes: kept
    CHECK_EQ(etr_vkn_ncull_tests(oc_behind, tiny, 0x4000, 7), ETR_NC_T_VISIBLE);   // a vertex behind the eye: no screen tests
    CHECK_EQ(etr_vkn_ncull_tests(oc_in, big_ccw, 0x4000 | 0x8000, 7), ETR_NC_T_VISIBLE); CHECK_EQ(etr_vkn_ncull_tests(oc_in, big_ccw, 0x4000, 7), ETR_NC_T_BACK);
    CHECK_EQ(etr_vkn_ncull_tests(oc_in, big_cw, 0x4000, 7), ETR_NC_T_VISIBLE); CHECK_EQ(etr_vkn_ncull_tests(oc_in, big_cw, 0x4000 | 0x8000, 7), ETR_NC_T_BACK);
    CHECK_EQ(etr_vkn_ncull_tests(oc_in, big_cw, 0, 7), ETR_NC_T_VISIBLE);   // two-sided: no back-face test
    CHECK_EQ(etr_vkn_ncull_tests(oc_in, tiny, 0, 7), ETR_NC_T_SMALL); CHECK_EQ(etr_vkn_ncull_tests(oc_in, tiny, 0, 3), ETR_NC_T_VISIBLE);
    const float on_int[6] = {10.499f, 10.6f, 10.9f, 10.6f, 10.6f, 10.9f};   // xmin + 0.499 = 10.998: no integer; a centre? x 10.5 not inside: small
    CHECK_EQ(etr_vkn_ncull_tests(oc_in, on_int, 0, 7), ETR_NC_T_SMALL);
    const float covers_centre[6] = {10.2f, 10.2f, 11.0f, 10.2f, 10.2f, 11.0f};   // covers (10.5, 10.5)
    CHECK_EQ(etr_vkn_ncull_tests(oc_in, covers_centre, 0, 7), ETR_NC_T_VISIBLE);
    CHECK_EQ(etr_vkn_ncull_covers(covers_centre, 64, 64, 0, 1.0f), 1); CHECK_EQ(etr_vkn_ncull_covers(tiny, 64, 64, 0, 1.0f), 0);
    // top-left rule: two triangles sharing the diagonal through pixel centres own each centre once
    const float ta[6] = {0, 0, 4, 0, 4, 4}, tb[6] = {0, 0, 4, 4, 0, 4}, sq_out[6] = {-10, -10, -5, -10, -5, -5};
    CHECK_EQ(etr_vkn_ncull_covers(ta, 16, 16, 0, 1.0f) + etr_vkn_ncull_covers(tb, 16, 16, 0, 1.0f), 16);
    CHECK_EQ(etr_vkn_ncull_covers(sq_out, 16, 16, 0, 1.0f), 0); CHECK_EQ(etr_vkn_ncull_covers(big_ccw, 200, 200, 1, -1.0f), 0); CHECK(etr_vkn_ncull_covers(big_ccw, 200, 200, 1, 1.0f) > 0);
    // the compaction model: two packets of one slot, an odd firstIndex, a run past s1
    uint16_t s1[64]; for (auto &x : s1) x = 0xeeee;
    uint32_t rec[5] = {0, 1, 7, 0, 0};
    const uint16_t ixa[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9}; const uint8_t va[3] = {1, 0, 1};
    CHECK_EQ(etr_vkn_ncull_model_append(rec, s1, 64, ixa, va, 3), 6); CHECK_EQ(rec[0], 6); CHECK_EQ(s1[7], 1); CHECK_EQ(s1[10], 7); CHECK_EQ(s1[6], 0xeeee);
    CHECK_EQ(etr_vkn_ncull_model_append(rec, s1, 64, ixa, va, 3), 6); CHECK_EQ(rec[0], 12); CHECK_EQ(s1[13], 1); CHECK_EQ(s1[19], 0xeeee);
    uint32_t r2[5] = {0, 1, 62, 0, 0}; CHECK_EQ(etr_vkn_ncull_model_append(r2, s1, 64, ixa, va, 3), 0); CHECK_EQ(r2[0], 6);   // counted, not stored
    printf("pure: done\n");
}

// ---------------------------------------------------------------- the kernel's interface in its SPIR-V
static void t_layout() {
    const size_t n = sizeof k_spv / 4; CHECK(n > 5 && k_spv[0] == 0x07230203u);
    bool int64 = false, phys = false; std::map<uint32_t, std::map<uint32_t, uint32_t>> off;
    for (size_t i = 5; i < n;) {
        const uint32_t wc = k_spv[i] >> 16, op = k_spv[i] & 0xffff; if (!wc) break;
        if (op == 17 && k_spv[i + 1] == 11) int64 = true;
        if (op == 17 && k_spv[i + 1] == 5347) phys = true;
        if (op == 72 && wc >= 5 && k_spv[i + 3] == 35) off[k_spv[i + 1]][k_spv[i + 2]] = k_spv[i + 4];   // OpMemberDecorate Offset
        i += wc;
    }
    CHECK(!int64); CHECK(phys);
    const uint32_t want_pk[12] = {0, 8, 16, 24, 32, 40, 48, 52, 56, 60, 64, 68}, want_pc[5] = {0, 8, 16, 24, 28};
    int found_pk = 0, found_pc = 0;
    for (auto &s : off) {
        if (s.second.size() == 12) { bool ok = true; for (uint32_t m = 0; m < 12; m++) ok = ok && s.second.count(m) && s.second[m] == want_pk[m]; found_pk += ok; }
        if (s.second.size() == 5) { bool ok = true; for (uint32_t m = 0; m < 5; m++) ok = ok && s.second.count(m) && s.second[m] == want_pc[m]; found_pc += ok; }
    }
    CHECK(found_pk >= 1); CHECK(found_pc >= 1);
    CHECK_EQ(sizeof(etr_vkn_ncull_packet), 72); CHECK_EQ(offsetof(etr_vkn_ncull_packet, tri_count), 48); CHECK_EQ(offsetof(etr_vkn_ncull_packet, s1_slots), 68);
    CHECK_EQ(sizeof(etr_vkn_ncull_push), 32); CHECK_EQ(offsetof(etr_vkn_ncull_push, tests), 24);
    printf("layout: %zu words, packet / push offsets as the C structs\n", n);
}

// ---------------------------------------------------------------- the engine on the fake device
static float *row(uint8_t *b, int r) { return (float *)(b + (size_t)r * 16); }
static std::vector<uint8_t> g_c1; static int g_c1_loaded, g_behind_culled;
struct Mesh { std::vector<float> pos; uint32_t nv = 0; };
struct Pk { uint32_t slot, word, first_tri, tris; int u32; uint64_t ib; std::vector<float> rows; int kind; };
static void load_c1() {
    const char *dir = getenv("ETR_NC_PACK"); g_c1.assign(4096, 0);
    if (!dir || !*dir) return;
    std::string p = std::string(dir) + "/2d648f247a14270d.xgs"; FILE *f = fopen(p.c_str(), "rb"); if (!f) return;
    std::vector<uint8_t> d(1 << 20); const size_t n = fread(d.data(), 1, d.size(), f); fclose(f);
    uint32_t h[8]; if (n < 32) return; memcpy(h, d.data(), 32); if (h[0] != 0x31534758) return;
    const size_t off = 32 + (size_t)h[3] * 32 + (size_t)h[4] * 4; if (off + h[5] > n) return;
    memcpy(g_c1.data(), d.data() + off, std::min<size_t>(h[5], g_c1.size())); g_c1_loaded = 1;
    printf("engine: c1 of 2d648f247a14270d from the pack (%u bytes)\n", h[5]);
}
// the old host check's camera (cscull_host.cpp): blocks of slot 0 (c3) / 1 (c4) per packet, slot 10 (c13) shared
static void setup_blocks(uint8_t *c13, uint8_t *a, uint8_t *b, int i) {
    auto persp = [&](int rw, int rx, int ry, int rz, float fl, float skew) { float *w = row(c13, rw), *x = row(c13, rx), *y = row(c13, ry), *z = row(c13, rz);
        w[0] = skew * 0.01f; w[1] = 0; w[2] = 1.0f; w[3] = 0.02f; x[0] = fl; x[1] = skew * 0.02f; x[2] = 0.01f; x[3] = 0; y[0] = -skew * 0.02f; y[1] = fl * 16.0f / 9.0f; y[2] = 0; y[3] = 0.01f; z[0] = 0; z[1] = 0; z[2] = 1.0f; z[3] = -0.2f; };
    persp(4, 5, 6, 7, 1.2f, 0.0f); persp(12, 14, 16, 18, 0.9f, 1.0f); persp(13, 15, 17, 19, 1.0f, -1.0f);
    row(c13, 206)[0] = 1.0f; row(c13, 101)[0] = 1280.0f; row(c13, 101)[1] = 720.0f; row(c13, 119)[0] = 0.0004f; row(c13, 119)[1] = -0.0003f;
    memset(a, 0, 4096); memset(b, 0, 4096);
    float *a5 = row(a, 5), *a6 = row(a, 6), *a7 = row(a, 7); const float ang = 0.05f * float(i);
    a5[0] = std::cos(ang); a5[1] = -std::sin(ang); a5[3] = 0.01f * float(i); a6[0] = std::sin(ang); a6[1] = std::cos(ang); a6[3] = -0.02f * float(i); a7[2] = 1.0f; a7[3] = 0.1f * float(i % 3);
    float *b13 = row(b, 13), *b14 = row(b, 14); b13[2] = 0.001f * float(i); b13[3] = -0.002f * float(i); b14[0] = 0.0f; b14[1] = 1.0f; b14[2] = 1.0f; b14[3] = 1.0f;
    const uint32_t flags = i % 5 == 1 ? 2u : i % 5 == 3 ? 6u : i % 5 == 4 ? 4u : 0u; memcpy(row(a, 14) + 3, &flags, 4);
}
static uint32_t rng = 12345; static float frand() { rng = rng * 1664525u + 1013904223u; return (float)(rng >> 8) / 16777216.0f; }
static int g_cover_bad, g_ref_culled[4], g_kdiff, g_kdiff_far;
static bool near_clip(const etr_vkn_ncull_dbg &d) {   // a vertex within rounding of a clip plane (x / y = +-w, z = 0 / w)
    for (int k = 0; k < 3; k++) {
        const float x = d.pos[k][0], y = d.pos[k][1], z = d.pos[k][2], w = d.pos[k][3], e = 1e-4f * (std::fabs(w) + std::fabs(x) + std::fabs(y) + std::fabs(z) + 1e-6f);
        if (std::fabs(x - w) < e || std::fabs(x + w) < e || std::fabs(y - w) < e || std::fabs(y + w) < e || std::fabs(z) < e || std::fabs(z - w) < e || std::fabs(w) < e) return true;
    }
    return false;
}
static void t_engine(int verify) {
    etr_vkn_ncull_test_reset(verify ? 2 : 1, 1);
    memset(g_arena, 0, ARENA);
    g_cover_bad = 0; g_behind_culled = 0; g_kdiff = 0; g_kdiff_far = 0; memset(g_ref_culled, 0, sizeof g_ref_culled); g_emul_tris = 0;
    // guest memory: s0 (records), s1 (lists), the vertex buffer, index lists; uniform blocks (CPU only: the engine gathers rows)
    uint8_t *s0 = g_arena, *s1 = g_arena + (1u << 20), *vb = g_arena + (8u << 20), *ibm = g_arena + (16u << 20);
    const uint64_t s0_size = 16384 * 20, s1_size = 4u << 20;
    std::vector<uint8_t> c13(65536), blkA(4096), blkB(4096);
    // the mesh: random triangles around the camera (in front, behind, off-screen, sub-pixel to screen-filling), every corner its own vertex
    const uint32_t T = 3000; Mesh m; m.pos.resize((size_t)T * 3 * 4); m.nv = T * 3;
    for (uint32_t t = 0; t < T; t++) {
        const float cx = (frand() - 0.5f) * 8.0f, cy = (frand() - 0.5f) * 5.0f, cz = (frand() < 0.15f ? -1.0f : 1.0f) * (0.5f + frand() * 20.0f);
        const float sz = frand() < 0.3f ? 0.001f + frand() * 0.01f : frand() < 0.5f ? 0.05f + frand() * 0.3f : 1.0f + frand() * 6.0f;
        for (int k = 0; k < 3; k++) { float *q = &m.pos[((size_t)t * 3 + k) * 4]; q[0] = cx + (frand() - 0.5f) * sz; q[1] = cy + (frand() - 0.5f) * sz; q[2] = cz + (frand() - 0.5f) * sz; q[3] = 1.0f; }
        if (t % 17 == 3) { float *q = &m.pos[(size_t)t * 12]; memcpy(q + 8, q, 16); }   // degenerate
    }
    memcpy(vb, m.pos.data(), m.pos.size() * 4);
    // packets: (slot, word bits, triangles, index width); two of slot 9; odd / even firstIndex
    struct Spec { uint32_t slot, bits, tris; int u32; } spec[] = {{3, 0x4000, 1, 0}, {5, 0x4000 | 0x8000, 63, 0}, {9, 0, 64, 1}, {9, 0, 65, 0}, {11, 0x4000, 700, 0},
                                                              {12, 0x4000, 129, 1}, {20, 0x4000 | 0x8000, 1000, 0}, {21, 0, 257, 0}, {22, 0x4000, 333, 1}, {30, 0x4000, 448, 0},
                                                              {41, 0, 100, 0}, {41, 0, 110, 1}, {41, 0, 120, 0}};   // [3.15б fix 27.11] one record, three draws (the phone's white holes)
    std::vector<Pk> pks; uint32_t tri0 = 0, first = 1; uint64_t ibo = 0;
    std::map<uint32_t, uint32_t> slot_first;
    const int K2d = etr_vkn_ncull_vs_kind(0x2d648f247a14270dull);
    const uint16_t (*tab)[2] = nullptr; const int nrows = etr_vkn_ncull_vs_rows(K2d, &tab);
    CHECK(K2d > 0); CHECK(nrows == 26 && tab); CHECK(etr_vkn_ncull_vs_ek(K2d) > 0);
    for (auto &sp : spec) {
        Pk p{}; p.slot = sp.slot; p.word = sp.slot | sp.bits; p.first_tri = tri0 % (T - 1100); p.tris = sp.tris; p.u32 = sp.u32; p.kind = K2d;
        tri0 += sp.tris + 37;
        p.ib = (uint64_t)(uintptr_t)(ibm + ibo);
        for (uint32_t k = 0; k < p.tris * 3; k++) { const uint32_t vi = p.first_tri * 3 + k; if (p.u32) memcpy(ibm + ibo + 4 * k, &vi, 4); else { const uint16_t v16 = (uint16_t)vi; memcpy(ibm + ibo + 2 * k, &v16, 2); } }
        ibo += ((uint64_t)p.tris * 3 * (p.u32 ? 4 : 2) + 15) & ~15ull;
        if (!slot_first.count(p.slot)) { slot_first[p.slot] = first; first += p.tris * 3 * 3 + 1; }   // (room for the packets of slots 9 / 41; odd starts)
        setup_blocks(c13.data(), blkA.data(), blkB.data(), (int)pks.size());
        p.rows.resize((size_t)nrows * 4);
        for (int r = 0; r < nrows; r++) {
            const unsigned sl = tab[r][0], rw = tab[r][1];
            const uint8_t *src = sl == 255 ? g_c1.data() : sl == 0 ? blkA.data() : sl == 1 ? blkB.data() : sl == 10 ? c13.data() : nullptr;
            if (src && (size_t)rw * 16 + 16 <= (sl == 10 ? c13.size() : sl == 255 ? g_c1.size() : 4096)) memcpy(&p.rows[(size_t)r * 4], src + (size_t)rw * 16, 16);
        }
        pks.push_back(p);
    }
    for (auto &kv : slot_first) { uint32_t w[5] = {0, 1, kv.second, 0, 0}; memcpy(s0 + (size_t)kv.first * 20, w, 20); }
    const VkCommandBuffer cbA = (VkCommandBuffer)(uintptr_t)0xa0, cbB = (VkCommandBuffer)(uintptr_t)0xb0;
    const uint64_t d0 = g_disp, comp0 = (uint64_t)g_comp_reset;
    auto in_of = [&](const Pk &p) {
        etr_vkn_ncull_in in{}; in.vs_key = 0x2d648f247a14270dull; in.word = p.word;
        in.s0 = {(uint64_t)(uintptr_t)s0, s0_size}; in.s1 = {(uint64_t)(uintptr_t)s1, s1_size};
        in.ib = p.ib; in.isz = p.u32 ? 4 : 2; in.count = p.tris * 3;
        in.nvn_fmt = 1; in.attr_offset = 0; in.stride = 16; in.divisor = 0; in.vb = {(uint64_t)(uintptr_t)vb, (uint64_t)m.nv * 16};
        in.rows = p.rows.data(); in.nrows = (uint32_t)nrows; in.screen_w = 1280; in.screen_h = 720; in.vp[0] = 0; in.vp[1] = 0; in.vp[2] = 1280; in.vp[3] = 720;
        return in;
    };
    // recording 1 on cbA: the first half, a pass end (the hook), the rest, an indirect draw (the explicit flush)
    for (size_t i = 0; i < pks.size() / 2; i++) { const etr_vkn_ncull_in in = in_of(pks[i]); etr_vkn_ncull_note(2, cbA, 100, &in); }
    CHECK(etr_vkn_ncull_pending(2)); CHECK(g_after != nullptr);
    if (g_after) g_after(cbA, 2);
    CHECK(!etr_vkn_ncull_pending(2)); CHECK_EQ(g_disp - d0, 1);
    for (size_t i = pks.size() / 2; i < pks.size(); i++) { const etr_vkn_ncull_in in = in_of(pks[i]); etr_vkn_ncull_note(2, cbA, 100, &in); }
    etr_vkn_ncull_flush(2, cbA, ETR_NC_W_INDIRECT);
    CHECK_EQ(g_disp - d0, 2); CHECK_EQ((uint64_t)g_comp_reset - comp0, 2); CHECK_EQ(etr_vkn_ncull_stat("noted"), pks.size());
    CHECK_EQ(etr_vkn_ncull_stat("flush_pass"), 1); CHECK_EQ(etr_vkn_ncull_stat("flush_ind"), 1);
    CHECK_EQ(etr_vkn_ncull_stat("multi"), 3);   // [3.15б fix] slot 9: two draws, slot 41: three
    // the reference: per slot, the set of visible triangles from the raw inputs; every culled triangle rasterised
    std::map<uint32_t, std::multiset<std::array<uint16_t, 3>>> want, got;
    for (auto &p : pks) {
        for (uint32_t t = 0; t < p.tris; t++) {
            float a[3][4]; int v[3]; std::array<uint16_t, 3> tri;
            for (int k = 0; k < 3; k++) { v[k] = (int)((p.first_tri + t) * 3 + (uint32_t)k); memcpy(a[k], &m.pos[(size_t)v[k] * 4], 16); tri[k] = (uint16_t)v[k]; }
            etr_vkn_ncull_dbg d; const int cls = etr_vkn_ncull_ref_classify(K2d, p.rows.data(), a, v, p.word, 7, &d);
            // [3.15б finish] the kernel's path (affine leaves + epilogue) on the same triangle: the records must hold exactly its set; where it
            // disagrees with the whole VS, the triangle must sit on a rounding threshold (screen bound / sliver / a clip plane)
            std::vector<float> blk((size_t)etr_vkn_ncull_block_rows(K2d) * 4);
            CHECK_EQ(etr_vkn_ncull_block(K2d, p.rows.data(), blk.data()), etr_vkn_ncull_block_rows(K2d));
            etr_vkn_ncull_dbg dk; const int kcls = etr_vkn_ncull_kern_classify(etr_vkn_ncull_vs_ek(K2d), blk.data(), a, v, p.word, 7, &dk);
            if (kcls != cls) { g_kdiff++; if (!etr_vkn_ncull_near(d.xy) && !near_clip(d)) { g_kdiff_far++; if (g_kdiff_far < 4) printf("  kernel path class %d vs reference %d away from thresholds\n", kcls, cls); } }
            g_ref_culled[cls]++;
            if (kcls == ETR_NC_T_VISIBLE) want[p.slot].insert(tri);
            if (kcls == ETR_NC_T_VISIBLE) continue;   // (kept by the kernel: nothing to check for holes)
            bool behind = false; float sx[6];
            for (int k = 0; k < 3; k++) { const float w = d.pos[k][3]; if (!(w > 0)) behind = true; else { sx[2 * k] = (d.pos[k][0] / w * 0.5f + 0.5f) * 1280.0f; sx[2 * k + 1] = (d.pos[k][1] / w * 0.5f + 0.5f) * 720.0f; } }
            if (behind) { if (kcls != ETR_NC_T_FRUSTUM) g_behind_culled++; continue; }   // (with the pack's c1 a vertex behind the eye is never culled by the screen tests)
            const uint32_t cov = kcls == ETR_NC_T_BACK ? etr_vkn_ncull_covers(sx, 1280, 720, 1, (p.word & 0x8000u) ? 1.0f : -1.0f) : etr_vkn_ncull_covers(sx, 1280, 720, 0, 1.0f);
            if (cov && !etr_vkn_ncull_near(d.xy)) { g_cover_bad++; if (g_cover_bad < 5) printf("  culled class %d covers %u pixel centres: (%.2f %.2f) (%.2f %.2f) (%.2f %.2f)\n", cls, cov, sx[0], sx[1], sx[2], sx[3], sx[4], sx[5]); }
        }
    }
    // the consumer: vkCmdDrawIndexedIndirect(record) = indices s1[firstIndex .. + indexCount)
    for (auto &kv : slot_first) {
        uint32_t w[5]; memcpy(w, s0 + (size_t)kv.first * 20, 20);
        CHECK_EQ(w[1], 1); CHECK_EQ(w[2], kv.second); CHECK_EQ(w[0] % 3, 0);
        const uint16_t *l = (const uint16_t *)s1 + w[2];
        for (uint32_t i = 0; i + 2 < w[0]; i += 3) got[kv.first].insert({l[i], l[i + 1], l[i + 2]});
    }
    size_t nwant = 0, ngot = 0; for (auto &kv : want) nwant += kv.second.size(); for (auto &kv : got) ngot += kv.second.size();
    CHECK(want == got); CHECK_EQ(ngot, nwant);
    CHECK_EQ(g_cover_bad, 0); CHECK_EQ(g_kdiff_far, 0);
    printf("engine: kernel path vs the whole VS: %d triangles classed differently, %d of them away from a rounding threshold\n", g_kdiff, g_kdiff_far);
    if (g_c1_loaded) CHECK_EQ(g_behind_culled, 0);
    printf("engine: triangles with a vertex behind the eye culled by a screen test: %d (%s)\n", g_behind_culled, g_c1_loaded ? "checked: c1 of the pack" : "not checked: no pack, c1 zero");
    printf("engine%s: %zu packets, %u triangles in, visible %zu (reference: frustum %d, back %d, small %d), records = reference sets per slot: %s, culled covering a pixel centre: %d\n",
           verify ? " (mode 2)" : "", pks.size(), (unsigned)(g_emul_tris), nwant, g_ref_culled[1], g_ref_culled[2], g_ref_culled[3], want == got ? "yes" : "NO", g_cover_bad);
    if (verify) {
        // the sampled packets are checked when the part's command buffer is begun again (its GPU work done): a ring of two
        etr_vkn_ncull_note(2, cbB, 101, nullptr);   // (nothing: a null input)
        etr_vkn_ncull_in in0 = in_of(pks[0]); in0.word = 0; etr_vkn_ncull_note(2, cbB, 101, &in0);   // a new recording on cbB (word 0: skipped)
        etr_vkn_ncull_in in1 = in0; etr_vkn_ncull_note(2, cbA, 102, &in1);                             // cbA again: verify runs over recording 1's samples
        CHECK(etr_vkn_ncull_stat("v_pk") >= 1); CHECK_EQ(etr_vkn_ncull_stat("v_mis"), 0); CHECK_EQ(etr_vkn_ncull_stat("v_cover"), 0);
        CHECK(etr_vkn_ncull_stat("v_list_pk") >= 1); CHECK_EQ(etr_vkn_ncull_stat("v_list"), 0); CHECK(g_copies >= 2);   // [3.15б fix] the lists as the draw reads them
        printf("verify: %llu sampled packets, %llu differing, %llu culled-but-covering\n", (unsigned long long)etr_vkn_ncull_stat("v_pk"),
               (unsigned long long)etr_vkn_ncull_stat("v_mis"), (unsigned long long)etr_vkn_ncull_stat("v_cover"));
        // a flipped bit is found: one more recording with a sampled packet, the emulated kernel lies about its first triangle
        for (auto &kv : slot_first) { uint32_t w[5] = {0, 1, kv.second, 0, 0}; memcpy(s0 + (size_t)kv.first * 20, w, 20); }
        g_flip_one = 1;
        for (size_t i = 0; i < pks.size(); i++) { const etr_vkn_ncull_in in = in_of(pks[i]); etr_vkn_ncull_note(2, cbA, 102, &in); }
        if (g_after) g_after(cbA, 2);
        const uint64_t m0 = etr_vkn_ncull_stat("v_mis");
        etr_vkn_ncull_note(2, cbB, 103, &in0); etr_vkn_ncull_note(2, cbA, 104, &in0);
        CHECK_EQ(g_flip_one, 0); CHECK(etr_vkn_ncull_stat("v_mis") >= m0 + 1);
        printf("verify: the flipped triangle is reported (%llu differing)\n", (unsigned long long)etr_vkn_ncull_stat("v_mis"));
        // [3.15б fix 27.11] the phone's failure class: runs counted in the record but not stored where the shading draw reads them
        for (auto &kv : slot_first) { uint32_t w[5] = {0, 1, kv.second, 0, 0}; memcpy(s0 + (size_t)kv.first * 20, w, 20); }
        memset(s1, 0, 1u << 20);
        g_drop_store = 1;
        for (size_t i = 0; i < pks.size(); i++) { const etr_vkn_ncull_in in = in_of(pks[i]); etr_vkn_ncull_note(2, cbA, 106, &in); }
        if (g_after) g_after(cbA, 2);
        g_drop_store = 0;
        const uint64_t l0 = etr_vkn_ncull_stat("v_list");
        etr_vkn_ncull_note(2, cbB, 107, &in0); etr_vkn_ncull_note(2, cbA, 108, &in0);
        CHECK(etr_vkn_ncull_stat("v_list") > l0);
        printf("verify: kept triangles missing from the shading draw's list are reported (%llu)\n", (unsigned long long)(etr_vkn_ncull_stat("v_list") - l0));
    }
}
// [3.15б finish 27.11] every decompiled kind: the kernel's path (the block measured from the rows by probes + the epilogue of the kind) against
// the whole VS on random rows / positions (the pack's c1 where the row is c1's): classes differ only on a rounding threshold; the time of the block
static void t_kinds() {
    const int n = etr_vkn_ncull_vs_kinds(); CHECK(n >= 30);
    uint64_t tris = 0, diff = 0, far = 0, oc_diff = 0, blocks = 0, bad_blocks = 0, blk_diff = 0; double ns = 0;
    for (int kind = 1; kind <= n; kind++) {
        const uint16_t (*tab)[2] = nullptr; const int nr = etr_vkn_ncull_vs_rows(kind, &tab); CHECK(nr > 0 && tab);
        const int ek = etr_vkn_ncull_vs_ek(kind), nb = etr_vkn_ncull_block_rows(kind); CHECK(ek >= 1 && ek <= 15); CHECK(nb > 0);
        std::vector<float> rows((size_t)nr * 4), blk((size_t)nb * 4);
        for (int set = 0; set < 40; set++) {
            for (int r = 0; r < nr; r++) for (int c = 0; c < 4; c++) {
                float v = (frand() - 0.5f) * 4.0f;
                if (tab[r][0] == 255 && g_c1_loaded) memcpy(&v, g_c1.data() + (size_t)tab[r][1] * 16 + 4 * c, 4);
                else if (c == 3 && frand() < 0.3f) { const uint32_t fl = (uint32_t)(frand() * 8.0f) * 2u; memcpy(&v, &fl, 4); }   // (flag words)
                rows[(size_t)r * 4 + c] = v;
            }
            struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
            const int got = etr_vkn_ncull_block(kind, rows.data(), blk.data());
            clock_gettime(CLOCK_MONOTONIC, &t1); ns += (double)(t1.tv_sec - t0.tv_sec) * 1e9 + (double)(t1.tv_nsec - t0.tv_nsec); blocks++;
            if (got != nb) { bad_blocks++; continue; }
            {   // the single affine run = the five double probes (coefficients and offsets within float rounding of the larger terms)
                std::vector<float> b5((size_t)nb * 4); CHECK_EQ(etr_vkn_ncull_block_probe5(kind, rows.data(), b5.data()), nb);
                for (size_t i = 0; i < b5.size(); i++) { const float x = blk[i], y = b5[i]; if (!(std::fabs(x - y) <= 1e-4f * (std::fabs(y) + 1.0f)) && !(x != x && y != y)) { blk_diff++; break; } }
            }
            for (int t = 0; t < 25; t++) {
                float a[3][4]; int v[3];
                for (int k = 0; k < 3; k++) { v[k] = (int)(frand() * 60000.0f); for (int c = 0; c < 3; c++) a[k][c] = (frand() - 0.5f) * 10.0f; a[k][3] = 1.0f; }
                const uint32_t word = 5u | (frand() < 0.5f ? 0x4000u : 0u) | (frand() < 0.5f ? 0x8000u : 0u);
                etr_vkn_ncull_dbg d, dk;
                const int rc = etr_vkn_ncull_ref_classify(kind, rows.data(), a, v, word, 7, &d), kc = etr_vkn_ncull_kern_classify(ek, blk.data(), a, v, word, 7, &dk);
                tris++;
                for (int k = 0; k < 3; k++) oc_diff += (d.oc[k] & 0x7f) != (dk.oc[k] & 0x7f) || (d.oc[k] >> 16) != (dk.oc[k] >> 16);
                if (rc != kc) { diff++; if (!etr_vkn_ncull_near(d.xy) && !near_clip(d)) { far++; if (far < 4) printf("  kind %d: kernel %d reference %d away from thresholds\n", kind, kc, rc); } }
            }
        }
    }
    {   // one kind hot (the game's case: a few kinds, many packets): the block's cost
        const int k2 = etr_vkn_ncull_vs_kind(0x2d648f247a14270dull); const int nr = etr_vkn_ncull_vs_rows(k2, nullptr), nb = etr_vkn_ncull_block_rows(k2);
        std::vector<float> rows((size_t)nr * 4), blk((size_t)nb * 4); for (auto &x : rows) x = frand();
        struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
        for (int i = 0; i < 4000; i++) { rows[i % rows.size()] += 1e-3f; etr_vkn_ncull_block(k2, rows.data(), blk.data()); }
        clock_gettime(CLOCK_MONOTONIC, &t1);
        printf("kinds: one kind hot: %.0f ns a block (4000 blocks)\n",((double)(t1.tv_sec - t0.tv_sec) * 1e9 + (double)(t1.tv_nsec - t0.tv_nsec)) / 4000.0);
    }
    CHECK_EQ(far, 0); CHECK(bad_blocks * 20 < blocks); CHECK_EQ(blk_diff, 0);
    printf("kinds: affine run vs five double probes: %llu blocks differ", (unsigned long long)blk_diff); puts("");
    printf("kinds: %d decompiled VS (epilogue kinds up to 15), %llu triangles on random rows: classes differ %llu (all on a rounding threshold: %s), vertex out-codes differ %llu; "
           "blocks %llu (probes disagreed %llu), %.0f ns a block\n", n, (unsigned long long)tris, (unsigned long long)diff, far ? "NO" : "yes", (unsigned long long)oc_diff,
           (unsigned long long)blocks, (unsigned long long)bad_blocks, blocks ? ns / (double)blocks : 0.0);
}
static void t_paths() {
    etr_vkn_ncull_test_reset(1, 1);
    memset(g_arena, 0, 2u << 20);
    uint8_t *s0 = g_arena, *s1 = g_arena + (1u << 20), *vb = g_arena + (8u << 20);
    static float rows[64 * 4];   /* (zero rows) */ float q[3 * 4] = {0, 0, 5, 1, 1, 0, 5, 1, 0, 1, 5, 1}; memcpy(vb, q, sizeof q);
    uint32_t r5[5] = {0, 1, 4, 0, 0}; memcpy(s0 + 7 * 20, r5, 20);
    static uint16_t outside_ib[3] = {0, 1, 2};   // an index list in no pool: copied
    const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0xc0;
    etr_vkn_ncull_in in{}; in.vs_key = 0x1234; in.word = 7 | 0x4000; in.s0 = {(uint64_t)(uintptr_t)s0, 16384 * 20}; in.s1 = {(uint64_t)(uintptr_t)s1, 1u << 20};
    in.ib = (uint64_t)(uintptr_t)outside_ib; in.isz = 2; in.count = 3; in.nvn_fmt = 1; in.stride = 16; in.vb = {(uint64_t)(uintptr_t)vb, 48}; in.rows = rows; in.nrows = (uint32_t)etr_vkn_ncull_vs_rows(etr_vkn_ncull_vs_kind(0x2d648f247a14270dull), nullptr);
    etr_vkn_ncull_note(4, cb, 200, &in);   // unknown VS: identity
    CHECK_EQ(etr_vkn_ncull_stat("id_vs"), 1); CHECK_EQ(etr_vkn_ncull_stat("idx_copy"), 1);
    in.vs_key = 0x2d648f247a14270dull; in.divisor = 1; etr_vkn_ncull_note(4, cb, 200, &in); CHECK_EQ(etr_vkn_ncull_stat("id_inst"), 1);
    in.divisor = 0; in.vb = {(uint64_t)(uintptr_t)q, 48}; etr_vkn_ncull_note(4, cb, 200, &in); CHECK_EQ(etr_vkn_ncull_stat("id_vtx"), 1);
    in.vb = {(uint64_t)(uintptr_t)vb, 48}; in.nvn_fmt = 9; etr_vkn_ncull_note(4, cb, 200, &in); CHECK_EQ(etr_vkn_ncull_stat("id_fmt"), 1);
    {   // [3.15б finish] packed positions: R16G16B16_UNORM, 6-byte stride (2-byte aligned words): tested, not identity
        const uint64_t t0 = etr_vkn_ncull_stat("tested");
        uint16_t pk6[9] = {0, 0, 40000, 65535, 0, 40000, 0, 65535, 40000}; memcpy(vb + 64, pk6, sizeof pk6);
        etr_vkn_ncull_in p6 = in; p6.nvn_fmt = 4; p6.stride = 6; p6.vb = {(uint64_t)(uintptr_t)(vb + 64), 18};
        etr_vkn_ncull_note(4, cb, 200, &p6); CHECK_EQ(etr_vkn_ncull_stat("tested"), t0 + 1); CHECK_EQ(etr_vkn_ncull_stat("id_stride"), 0);
        float f[4]; etr_vkn_ncull_ref_fetch((const uint8_t *)pk6 + 6, ETR_NC_F_RGB16_UNORM, f);
        CHECK(f[0] == 1.0f && f[1] == 0.0f && std::fabs(f[2] - 40000.0f / 65535.0f) < 1e-7f && f[3] == 1.0f);
        etr_vkn_ncull_in p7 = p6; p7.stride = 7; etr_vkn_ncull_note(4, cb, 200, &p7); CHECK_EQ(etr_vkn_ncull_stat("id_stride"), 1);   // (odd stride: identity)
    }
    in.nvn_fmt = 1; in.word = 0; etr_vkn_ncull_note(4, cb, 200, &in); CHECK_EQ(etr_vkn_ncull_stat("skip0"), 1);
    static uint32_t outside_s0[16384 * 5];   // records in no pool: the packet is lost
    etr_vkn_ncull_in bad = in; bad.word = 7; bad.s0 = {(uint64_t)(uintptr_t)outside_s0, 16384 * 20}; etr_vkn_ncull_note(4, cb, 200, &bad); CHECK_EQ(etr_vkn_ncull_stat("lost_rec"), 1);
    if (g_after) g_after(cb, 4);
    uint32_t w[5]; memcpy(w, s0 + 7 * 20, 20);
    CHECK_EQ(w[0], 3 * 4 + 3 * 2);   // the four identity packets of slot 7 append their triangle each (untested); the packed one + the odd-stride one too
    const uint16_t *l = (const uint16_t *)s1 + 4; CHECK(l[0] == 0 && l[1] == 1 && l[2] == 2 && l[9] == 0 && l[11] == 2);
    // a recording that ends without a dispatch: its batch is lost (counted), the next recording starts clean
    etr_vkn_ncull_note(4, cb, 201, &in); in.word = 7; etr_vkn_ncull_note(4, cb, 201, &in);
    const uint64_t lr = etr_vkn_ncull_stat("lost_room");
    etr_vkn_ncull_note(4, (VkCommandBuffer)(uintptr_t)0xd0, 202, &in);
    CHECK_EQ(etr_vkn_ncull_stat("lost_room"), lr + 1);
    if (g_after) g_after((VkCommandBuffer)(uintptr_t)0xd0, 4);
    // parts across a ring of two command buffers, many recordings: chunks reused (ASan: nothing leaks or overruns)
    for (int f = 0; f < 40; f++) { const VkCommandBuffer c = (VkCommandBuffer)(uintptr_t)(f & 1 ? 0xe0 : 0xf0); g_frame++; for (int k = 0; k < 50; k++) etr_vkn_ncull_note(5, c, 300 + (uint64_t)f, &in); if (g_after) g_after(c, 5); }
    printf("paths: identity (vs %llu, instanced %llu, vertices %llu, format %llu), index copies %llu, word 0 %llu, lost (record %llu, room %llu): as expected\n",
           (unsigned long long)etr_vkn_ncull_stat("id_vs"), (unsigned long long)etr_vkn_ncull_stat("id_inst"), (unsigned long long)etr_vkn_ncull_stat("id_vtx"),
           (unsigned long long)etr_vkn_ncull_stat("id_fmt"), (unsigned long long)etr_vkn_ncull_stat("idx_copy"), (unsigned long long)etr_vkn_ncull_stat("skip0"),
           (unsigned long long)etr_vkn_ncull_stat("lost_rec"), (unsigned long long)etr_vkn_ncull_stat("lost_room"));
}
// [3.15б fix 27.11] s1 in two physical runs: every record's list is read by the shading draw through etr_vkn_ncull_draw_ib's view, where
// the kernel stored it (records in the second run: bound at their own piece); a record whose piece cannot be bound is lost (count 0, -1)
static void t_split() {
    etr_vkn_ncull_test_reset(1, 1);
    memset(g_arena, 0, 2u << 20);
    uint8_t *s0 = g_arena, *s1 = g_arena + (1u << 20), *vb = g_arena + (8u << 20);
    VkBuffer ph = VK_NULL_HANDLE; VkBufferCreateInfo bci{}; bci.size = 4u << 20; vkCreateBuffer(g_dev.dev, &bci, nullptr, &ph);
    VkDeviceMemory pm; VkMemoryAllocateInfo mai{}; mai.allocationSize = 4u << 20; vkAllocateMemory(g_dev.dev, &mai, nullptr, &pm); vkBindBufferMemory(g_dev.dev, ph, pm, 0);
    g_sp_lo = (uint64_t)(uintptr_t)s1; g_sp_mid = g_sp_lo + 65536; g_sp_hi = g_sp_lo + (1u << 20); g_sp_buf = ph; g_sp_off = 1u << 20;
    float q[6 * 4] = {0, 0, 5, 1, 1, 0, 5, 1, 0, 1, 5, 1, 2, 2, 5, 1, 3, 2, 5, 1, 2, 3, 5, 1}; memcpy(vb, q, sizeof q);
    static uint16_t ib[6] = {0, 1, 2, 3, 4, 5};
    const uint32_t firsts[3] = {8, 40001, 300};   // (halves: in the first run; in the second; the third record's run is placed below)
    for (int r = 0; r < 3; r++) { uint32_t w[5] = {0, 1, firsts[r], 0, 0}; memcpy(s0 + (size_t)(r + 1) * 20, w, 20); }
    const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x1c0;
    etr_vkn_ncull_in in{}; in.vs_key = 0x1234;   // (unknown VS: identity packets, every triangle appended)
    in.s0 = {(uint64_t)(uintptr_t)s0, 16384 * 20}; in.s1 = {(uint64_t)(uintptr_t)s1, 1u << 20}; in.ib = (uint64_t)(uintptr_t)ib; in.isz = 2; in.count = 6;
    in.nvn_fmt = 1; in.stride = 16; in.vb = {(uint64_t)(uintptr_t)vb, sizeof q};
    for (int r = 0; r < 2; r++) for (int k = 0; k < 3; k++) { in.word = (uint32_t)(r + 1); etr_vkn_ncull_note(6, cb, 500, &in); }   // three draws a record
    static uint8_t ib8[6] = {0, 1, 2, 3, 4, 5};   // a u8 list (its own index size, not read as u16)
    { etr_vkn_ncull_in i8 = in; i8.ib = (uint64_t)(uintptr_t)ib8; i8.isz = 1; i8.word = 3; etr_vkn_ncull_note(6, cb, 500, &i8); }
    { etr_vkn_ncull_in st = in; st.word = 3; st.not_list = 1; etr_vkn_ncull_note(6, cb, 500, &st); CHECK_EQ(etr_vkn_ncull_stat("topo"), 1); }   // (a strip: not culled)
    if (g_after) g_after(cb, 6);
    { uint32_t w[5]; memcpy(w, s0 + 3 * 20, 20); CHECK_EQ(w[0], 6); const uint16_t *l = (const uint16_t *)s1 + w[2]; CHECK(l[0] == 0 && l[1] == 1 && l[2] == 2 && l[3] == 3 && l[5] == 5); }
    CHECK_EQ(etr_vkn_ncull_stat("s1_short"), 1); CHECK_EQ(etr_vkn_ncull_stat("lost_s1"), 0);
    for (int r = 0; r < 2; r++) {
        uint32_t w[5]; memcpy(w, s0 + (size_t)(r + 1) * 20, 20); CHECK_EQ(w[0], 18);
        VkBuffer b = VK_NULL_HANDLE; uint64_t o = 0;
        CHECK_EQ(etr_vkn_ncull_draw_ib((uint64_t)(uintptr_t)s1, (uint64_t)(uintptr_t)(s0 + (size_t)(r + 1) * 20), &b, &o), 1);
        CHECK(b == (r ? ph : POOLBUF));
        const uint16_t *l = (const uint16_t *)(fake_mem(b) + o) + w[2];   // what vkCmdDrawIndexedIndirect reads: the bound buffer at firstIndex
        int ok = 1; for (uint32_t i = 0; i < w[0]; i++) ok &= l[i] == ib[i % 6];
        CHECK(ok);
    }
    CHECK_EQ(etr_vkn_ncull_stat("draw_ib_moved"), 1);
    // the same guest s1 bytes of record 2 are NOT what the draw reads (the second run is elsewhere): the old base binding would lose it
    { const uint16_t *g = (const uint16_t *)s1 + firsts[1]; CHECK(g[0] == 0 && g[1] == 0 && g[2] == 0); }
    // a second run placed below 2 x firstIndex in its buffer: unbindable - the record is lost, the draw path says -1
    g_sp_off = 0; etr_vkn_ncull_test_reset(1, 1);
    in.word = 2; etr_vkn_ncull_note(6, cb, 501, &in); if (g_after) g_after(cb, 6);
    CHECK_EQ(etr_vkn_ncull_stat("lost_s1"), 1); CHECK_EQ(etr_vkn_ncull_stat("s1_beyond"), 1);
    { in.word = 1; etr_vkn_ncull_note(6, cb, 502, &in); if (g_after) g_after(cb, 6); }   // (registers the binding again after the reset)
    VkBuffer b = VK_NULL_HANDLE; uint64_t o = 0;
    CHECK_EQ(etr_vkn_ncull_draw_ib((uint64_t)(uintptr_t)s1, (uint64_t)(uintptr_t)(s0 + 2 * 20), &b, &o), -1);
    CHECK_EQ(etr_vkn_ncull_draw_ib((uint64_t)(uintptr_t)s1 + 2, (uint64_t)(uintptr_t)(s0 + 2 * 20), &b, &o), 0);   // (another index buffer: not ours)
    printf("split: s1 in two physical runs: lists read where the kernel stored them (one draw bound at its own piece), an unbindable record lost: as expected\n");
    g_sp_hi = 0; vkDestroyBuffer(g_dev.dev, ph, nullptr); vkFreeMemory(g_dev.dev, pm, nullptr);
}
// [cull3 28.11] the phone's white surfaces / weapon at CULL=1 (f37 r5 / r5b / r5c): records the shading pass reads must have a writer that
// frame. (1) The ledger: reads (logged at the indirect draw, possibly BEFORE the pre-pass note of the same frame - the engine records them
// on two threads at once) against the kernel's packets and the culling GSs that stayed; a record nobody wrote = NEVER WRITTEN, one written
// only a frame later = skew; a record read with another index buffer is counted. (2) Strips / fans (pass-through packets the kernel did
// not take before) get their full-count record: the assembled list, as the GS saw it. (3) CULL=2 list-checks identity packets (the
// weapon's: skinned, never tested) and finds a lost run there; a u32 list past 16 bits is counted.
static void t_ledger() {
    etr_vkn_ncull_test_reset(1, 1);
    memset(g_arena, 0, 2u << 20);
    uint8_t *s0 = g_arena, *s1 = g_arena + (1u << 20), *vb = g_arena + (8u << 20);
    float q[3 * 4] = {0, 0, 5, 1, 1, 0, 5, 1, 0, 1, 5, 1}; memcpy(vb, q, sizeof q);
    uint16_t *ib = (uint16_t *)(g_arena + (9u << 20)); ib[0] = 0; ib[1] = 1; ib[2] = 2;
    for (int r = 1; r <= 8; r++) { uint32_t w[5] = {0, 1, (uint32_t)(r * 16), 0, 0}; memcpy(s0 + (size_t)r * 20, w, 20); }
    etr_vkn_ncull_in in{}; in.vs_key = 0x77;   // (unknown VS: identity packets)
    in.s0 = {(uint64_t)(uintptr_t)s0, 16384 * 20}; in.s1 = {(uint64_t)(uintptr_t)s1, 1u << 20}; in.ib = (uint64_t)(uintptr_t)ib; in.isz = 2; in.count = 3;
    in.nvn_fmt = 1; in.stride = 16; in.vb = {(uint64_t)(uintptr_t)vb, sizeof q};
    const uint64_t S1 = (uint64_t)(uintptr_t)s1;
    auto rec = [&](int slot) { return (uint64_t)(uintptr_t)(s0 + (size_t)slot * 20); };
    const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x2c0, cb2 = (VkCommandBuffer)(uintptr_t)0x2d0;
    g_frame = 1000;
    etr_vkn_ncull_ind_read(S1, 2, rec(1));   // (a read before anything registered the pair: not ours yet)
    CHECK_EQ(etr_vkn_ncull_stat("l_other"), 1);
    in.word = 1; etr_vkn_ncull_note(4, cb, 900, &in);
    in.word = 2; etr_vkn_ncull_note(4, cb, 900, &in);
    etr_vkn_ncull_ind_read(S1, 2, rec(6));   // read first, noted later in the same frame (parallel recording): written
    in.word = 6; etr_vkn_ncull_note(4, cb, 900, &in);
    { etr_vkn_ncull_in g = in; g.word = 5 | 0x4000; etr_vkn_ncull_gs_fed(&g); }   // a culling GS that stayed writes slot 5
    for (int slot : {1, 2, 3, 4, 5}) etr_vkn_ncull_ind_read(S1, 2, rec(slot));   // 3: nobody; 4: only next frame
    etr_vkn_ncull_ind_read(S1 + 64, 2, rec(1));   // our record read with another index buffer
    etr_vkn_ncull_ind_read(S1, 4, rec(2));        // ... or as a u32 list
    etr_vkn_ncull_ind_read(S1, 2, (uint64_t)(uintptr_t)(g_arena + (12u << 20)));   // another indirect draw
    if (g_after) g_after(cb, 4);
    g_frame = 1001;
    in.word = 4; etr_vkn_ncull_note(4, cb2, 901, &in);
    if (g_after) g_after(cb2, 4);
    etr_vkn_ncull_ledger_flush();
    CHECK_EQ(etr_vkn_ncull_stat("l_frames"), 2); CHECK_EQ(etr_vkn_ncull_stat("l_reads"), 6);
    CHECK_EQ(etr_vkn_ncull_stat("l_kern"), 3); CHECK_EQ(etr_vkn_ncull_stat("l_gs"), 1);
    CHECK_EQ(etr_vkn_ncull_stat("l_never"), 2); CHECK_EQ(etr_vkn_ncull_stat("l_skew"), 1);
    CHECK_EQ(etr_vkn_ncull_stat("l_other_ib"), 2); CHECK_EQ(etr_vkn_ncull_stat("l_other"), 2); CHECK_EQ(etr_vkn_ncull_stat("l_ind"), 10);
    CHECK_EQ(etr_vkn_ncull_stat("l_twice"), 0);
    { g_frame = 1500; in.word = 2; etr_vkn_ncull_note(4, cb, 950, &in); if (g_after) g_after(cb, 4); etr_vkn_ncull_note(4, cb2, 951, &in); if (g_after) g_after(cb2, 4); }   // one record, two recordings, one frame
    CHECK_EQ(etr_vkn_ncull_stat("l_twice"), 1); CHECK_EQ(etr_vkn_ncull_stat("multi"), 0);
    // frames recycled through the 8 entries: a frame is checked when its entry comes round (nothing lost, nothing counted twice)
    for (int f = 0; f < 20; f++) {
        g_frame = 2000 + (uint64_t)f; const VkCommandBuffer c = (VkCommandBuffer)(uintptr_t)(f & 1 ? 0x3c0 : 0x3d0);
        in.word = 7; etr_vkn_ncull_note(5, c, 1000 + (uint64_t)f, &in); etr_vkn_ncull_ind_read(S1, 2, rec(7)); etr_vkn_ncull_ind_read(S1, 2, rec(8));
        if (g_after) g_after(c, 5);
    }
    CHECK_EQ(etr_vkn_ncull_stat("l_frames"), 3 + 12);   // (frame 1500 checked when 2004 took its entry, 2000..2011 when 2008..2019 took theirs)
    etr_vkn_ncull_ledger_flush();
    CHECK_EQ(etr_vkn_ncull_stat("l_frames"), 3 + 20); CHECK_EQ(etr_vkn_ncull_stat("l_never"), 2 + 20); CHECK_EQ(etr_vkn_ncull_stat("l_kern"), 3 + 20);
    printf("ledger: reads %llu (kernel %llu, GS %llu, NEVER WRITTEN %llu, skew %llu), other index buffer %llu, other indirect %llu: as expected\n",
           (unsigned long long)etr_vkn_ncull_stat("l_reads"), (unsigned long long)etr_vkn_ncull_stat("l_kern"), (unsigned long long)etr_vkn_ncull_stat("l_gs"),
           (unsigned long long)etr_vkn_ncull_stat("l_never"), (unsigned long long)etr_vkn_ncull_stat("l_skew"), (unsigned long long)etr_vkn_ncull_stat("l_other_ib"),
           (unsigned long long)etr_vkn_ncull_stat("l_other"));
}
// [cull4 28.11] the phone (fast37c): "own loops + DM_VK_NATIVE_CULL=1 -> the shading pass reads records nobody writes (white)". The gap
// that hid it: reads of records whose (s0, s1) pair NO pre-pass packet / culling GS ever fed were "other indirect draws" for the ledger
// (blind: NEVER WRITTEN 0). Our shading loop now tells the ledger every record run it reads (etr_vkn_ncull_site): (1) such reads are
// NEVER WRITTEN ("unfed") and after 3 checked frames with gaps the safety latch turns the six sites to full lists (site() = 1; the twin
// of W_DrawInd asks full_at for the records of fed pairs); (2) CULL=2 counts, never latches; (3) CULL_SAFE=0 reports only; (4) no false
// alarm: a read before the same frame's note (the shading records first) is written, a pair only a culling GS feeds is known.
static void t_safety() {
    etr_vkn_ncull_test_reset(1, 1); etr_vkn_ncull_test_safe(1);
    memset(g_arena, 0, 5u << 20);
    uint8_t *s0 = g_arena, *s1 = g_arena + (1u << 20), *s0b = g_arena + (3u << 20), *s1b = g_arena + (4u << 20), *vb = g_arena + (8u << 20);
    float q[3 * 4] = {0, 0, 5, 1, 1, 0, 5, 1, 0, 1, 5, 1}; memcpy(vb, q, sizeof q);
    uint16_t *ib = (uint16_t *)(g_arena + (9u << 20)); ib[0] = 0; ib[1] = 1; ib[2] = 2;
    for (int r = 1; r <= 12; r++) { uint32_t w[5] = {0, 1, (uint32_t)(r * 16), 0, 0}; memcpy(s0 + (size_t)r * 20, w, 20); memcpy(s0b + (size_t)r * 20, w, 20); }
    etr_vkn_ncull_in in{}; in.vs_key = 0x77;
    in.s0 = {(uint64_t)(uintptr_t)s0, 16384 * 20}; in.s1 = {(uint64_t)(uintptr_t)s1, 1u << 20}; in.ib = (uint64_t)(uintptr_t)ib; in.isz = 2; in.count = 3;
    in.nvn_fmt = 1; in.stride = 16; in.vb = {(uint64_t)(uintptr_t)vb, sizeof q};
    const uint64_t S1 = (uint64_t)(uintptr_t)s1, S1B = (uint64_t)(uintptr_t)s1b;
    auto rec = [&](int slot) { return (uint64_t)(uintptr_t)(s0 + (size_t)slot * 20); };
    auto recb = [&](int slot) { return (uint64_t)(uintptr_t)(s0b + (size_t)slot * 20); };
    // (0) the reproduction, as before cull4 (the draws' reads only): a pre-pass that never reaches the note, the shading reading its records
    // every frame - the ledger is blind: all "other indirect", NEVER WRITTEN 0, nothing latches (the white of fast37c would go unseen)
    for (int f = 0; f < 12; f++) { g_frame = 2900 + (uint64_t)f; etr_vkn_ncull_ind_read(S1, 2, rec(10)); etr_vkn_ncull_ind_read(S1, 2, rec(11)); }
    etr_vkn_ncull_ledger_flush();
    CHECK_EQ(etr_vkn_ncull_stat("l_other"), 24); CHECK_EQ(etr_vkn_ncull_stat("l_never"), 0); CHECK_EQ(etr_vkn_ncull_stat("full"), 0);
    etr_vkn_ncull_test_reset(1, 1);
    // (1) the bypass at CULL=1: nothing fed, our loop reads slots 10 / 11 every frame
    int lat = -1;
    for (int f = 0; f < 12; f++) {
        g_frame = 3000 + (uint64_t)f;
        const int full = etr_vkn_ncull_site(rec(10), 2);
        if (full && lat < 0) lat = f;
        etr_vkn_ncull_ind_read(S1, 2, rec(10)); etr_vkn_ncull_ind_read(S1, 2, rec(11));   // (the draws themselves: no fed pair = "other")
    }
    CHECK_EQ(lat, 11);   // (3000..3002 checked when 3008..3010 took their entries: latched at 3010's check, site() = 1 from 3011)
    CHECK_EQ(etr_vkn_ncull_stat("full"), 1); CHECK_EQ(etr_vkn_ncull_stat("l_other"), 24); CHECK_EQ(etr_vkn_ncull_stat("site"), 24);
    CHECK_EQ(etr_vkn_ncull_stat("full_draws"), 2);
    CHECK_EQ(etr_vkn_ncull_full_at(rec(10)), 0);   // (no fed pair holds it: the twin cannot tell - our loop's site() does)
    etr_vkn_ncull_ledger_flush();
    CHECK_EQ(etr_vkn_ncull_stat("l_unfed"), 22); CHECK_EQ(etr_vkn_ncull_stat("l_never"), 22); CHECK_EQ(etr_vkn_ncull_stat("l_kern"), 0);
    CHECK(etr_vkn_ncull_stat("l_gapf") >= 3);
    g_frame = 3100; in.word = 3; etr_vkn_ncull_note(4, (VkCommandBuffer)(uintptr_t)0x4c0, 1200, &in); if (g_after) g_after((VkCommandBuffer)(uintptr_t)0x4c0, 4);
    CHECK_EQ(etr_vkn_ncull_full_at(rec(3)), 1); CHECK_EQ(etr_vkn_ncull_full_at(recb(3)), 0);   // (a fed pair now: the twin draws its records full)
    // (2) CULL=2: counted, never latched
    etr_vkn_ncull_test_reset(2, 1);
    for (int f = 0; f < 12; f++) { g_frame = 4000 + (uint64_t)f; CHECK_EQ(etr_vkn_ncull_site(rec(10), 2), 0); }
    etr_vkn_ncull_ledger_flush();
    CHECK_EQ(etr_vkn_ncull_stat("full"), 0); CHECK_EQ(etr_vkn_ncull_stat("l_unfed"), 24);
    // (3) CULL=1, DM_VK_NATIVE_CULL_SAFE=0: report only
    etr_vkn_ncull_test_reset(1, 1); etr_vkn_ncull_test_safe(0);
    for (int f = 0; f < 12; f++) { g_frame = 4500 + (uint64_t)f; CHECK_EQ(etr_vkn_ncull_site(rec(10), 2), 0); }
    etr_vkn_ncull_ledger_flush();
    CHECK_EQ(etr_vkn_ncull_stat("full"), 0); CHECK_EQ(etr_vkn_ncull_stat("l_unfed"), 24);
    etr_vkn_ncull_test_safe(1);
    // (4) fed pairs, the shading's read first (frame 0: neither pair known yet): no gap, no latch
    etr_vkn_ncull_test_reset(1, 1);
    etr_vkn_ncull_in gin = in; gin.s0 = {(uint64_t)(uintptr_t)s0b, 16384 * 20}; gin.s1 = {S1B, 1u << 20}; gin.word = 2 | 0x4000;
    for (int f = 0; f < 12; f++) {
        g_frame = 5000 + (uint64_t)f; const VkCommandBuffer c = (VkCommandBuffer)(uintptr_t)(f & 1 ? 0x5c0 : 0x5d0);
        CHECK_EQ(etr_vkn_ncull_site(rec(1), 1), 0); CHECK_EQ(etr_vkn_ncull_site(recb(2), 1), 0);
        in.word = 1; etr_vkn_ncull_note(4, c, 1300 + (uint64_t)f, &in); etr_vkn_ncull_gs_fed(&gin);
        etr_vkn_ncull_ind_read(S1, 2, rec(1)); etr_vkn_ncull_ind_read(S1B, 2, recb(2));
        if (g_after) g_after(c, 4);
    }
    etr_vkn_ncull_ledger_flush();
    CHECK_EQ(etr_vkn_ncull_stat("l_never"), 0); CHECK_EQ(etr_vkn_ncull_stat("l_unfed"), 0); CHECK_EQ(etr_vkn_ncull_stat("full"), 0);
    CHECK_EQ(etr_vkn_ncull_stat("l_kern"), 13); CHECK_EQ(etr_vkn_ncull_stat("l_gs"), 13);   // (12 reads each + frame 0's early read through site())
    CHECK_EQ(etr_vkn_ncull_stat("l_other"), 0);
    printf("safety: unfed reads of a bypassed pre-pass caught (NEVER WRITTEN), latched after 3 frames at CULL=1 (full lists), counted only at CULL=2 / SAFE=0, "
           "reads before the same frame's note and GS-only pairs clean: as expected\n");
}
static void t_strip() {
    {   // pure: Vulkan's assembly order, restart, u8 / u32
        const uint16_t st[5] = {10, 11, 12, 13, 14}; uint16_t o[15];
        CHECK_EQ(etr_vkn_ncull_assemble(5, 0, 0xffffffffu, st, 2, 5, o), 9);
        const uint16_t w1[9] = {10, 11, 12, 12, 11, 13, 12, 13, 14}; CHECK(!memcmp(o, w1, sizeof w1));
        CHECK_EQ(etr_vkn_ncull_assemble(6, 0, 0xffffffffu, st, 2, 4, o), 6);
        const uint16_t w2[6] = {11, 12, 10, 12, 13, 10}; CHECK(!memcmp(o, w2, sizeof w2));
        const uint16_t rs[8] = {1, 2, 3, 0xffff, 4, 5, 6, 7}; uint16_t o2[24];
        CHECK_EQ(etr_vkn_ncull_assemble(5, 1, 0xffffffffu, rs, 2, 8, o2), 9);
        const uint16_t w3[9] = {1, 2, 3, 4, 5, 6, 6, 5, 7}; CHECK(!memcmp(o2, w3, sizeof w3));
        CHECK_EQ(etr_vkn_ncull_assemble(5, 0, 0xffffffffu, rs, 2, 8, o2), 18);   // (restart off: 0xffff is a vertex)
        const uint8_t b8[4] = {3, 4, 5, 6}; uint8_t o8[12];
        CHECK_EQ(etr_vkn_ncull_assemble(5, 0, 0, b8, 1, 4, o8), 6); CHECK(o8[3] == 5 && o8[4] == 4 && o8[5] == 6);
        const uint32_t b32[3] = {70000, 70001, 70002}; uint32_t o32[9];
        CHECK_EQ(etr_vkn_ncull_assemble(6, 0, 0, b32, 4, 3, o32), 3); CHECK(o32[0] == 70001 && o32[2] == 70000);
        CHECK_EQ(etr_vkn_ncull_assemble(4, 0, 0, b32, 4, 3, o32), 0); CHECK_EQ(etr_vkn_ncull_assemble(5, 0, 0, b32, 4, 2, o32), 0);
    }
    etr_vkn_ncull_test_reset(1, 1);
    memset(g_arena, 0, 2u << 20);
    uint8_t *s0 = g_arena, *s1 = g_arena + (1u << 20), *vb = g_arena + (8u << 20);
    float q[5 * 4] = {0}; memcpy(vb, q, sizeof q);
    static uint16_t st[5] = {0, 1, 2, 3, 4};
    uint32_t w[5] = {0, 1, 33, 0, 0}; memcpy(s0 + 9 * 20, w, 20);
    etr_vkn_ncull_in in{}; in.vs_key = 0x2d648f247a14270dull; in.word = 9 | 0x4000;
    in.s0 = {(uint64_t)(uintptr_t)s0, 16384 * 20}; in.s1 = {(uint64_t)(uintptr_t)s1, 1u << 20}; in.ib = (uint64_t)(uintptr_t)st; in.isz = 2; in.count = 5;
    in.not_list = 1; in.prim = 5; in.nvn_fmt = 1; in.stride = 16; in.vb = {(uint64_t)(uintptr_t)vb, sizeof q};
    const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x4c0;
    etr_vkn_ncull_note(4, cb, 1200, &in);
    { etr_vkn_ncull_in pt = in; pt.prim = 0; pt.word = 10; etr_vkn_ncull_note(4, cb, 1200, &pt); }   // points: still not culled (counted)
    if (g_after) g_after(cb, 4);
    memcpy(w, s0 + 9 * 20, 20);
    CHECK_EQ(w[0], 9); CHECK_EQ(etr_vkn_ncull_stat("asm"), 1); CHECK_EQ(etr_vkn_ncull_stat("topo"), 1);
    const uint16_t *l = (const uint16_t *)s1 + 33, want[9] = {0, 1, 2, 2, 1, 3, 2, 3, 4};
    int ok = 1; for (int i = 0; i < 9; i++) ok &= l[i] == want[i];
    CHECK(ok);
    printf("strip: a strip's record has its full count (%u indices), the assembled list in s1; points still counted: as expected\n", w[0]);
}
static void t_verify_identity() {
    etr_vkn_ncull_test_reset(2, 1);
    memset(g_arena, 0, 2u << 20);
    uint8_t *s0 = g_arena, *s1 = g_arena + (1u << 20), *vb = g_arena + (8u << 20);
    float q[3 * 4] = {0}; memcpy(vb, q, sizeof q);
    uint16_t *ib = (uint16_t *)(g_arena + (9u << 20)); for (int i = 0; i < 300; i++) ib[i] = (uint16_t)(i % 7);
    uint32_t *ib32 = (uint32_t *)(g_arena + (10u << 20)); ib32[0] = 0; ib32[1] = 1; ib32[2] = 70000;
    uint32_t w[5] = {0, 1, 40, 0, 0}; memcpy(s0 + 3 * 20, w, 20);
    etr_vkn_ncull_in in{}; in.vs_key = 0x99; in.word = 3;   // the weapon's kind: no decompiled VS (identity)
    in.s0 = {(uint64_t)(uintptr_t)s0, 16384 * 20}; in.s1 = {(uint64_t)(uintptr_t)s1, 1u << 20}; in.ib = (uint64_t)(uintptr_t)ib; in.isz = 2; in.count = 300;
    in.nvn_fmt = 1; in.stride = 16; in.vb = {(uint64_t)(uintptr_t)vb, sizeof q};
    const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x5c0;
    for (int round = 0; round < 2; round++) {   // 0: the kernel stores the lists; 1: it counts them but stores nothing (the lost-run failure)
        etr_vkn_ncull_test_reset(2, 1); g_drop_store = round;   // (the context's first packet is the sampled one)
        const uint64_t lp = etr_vkn_ncull_stat("v_list_pk"), lm = etr_vkn_ncull_stat("v_list");
        memcpy(s0 + 3 * 20, w, 20); memset(s1, 0, 4096);
        etr_vkn_ncull_note(6, cb, 1300 + (uint64_t)round * 2, &in);
        if (g_after) g_after(cb, 6);
        etr_vkn_ncull_note(6, cb, 1301 + (uint64_t)round * 2, &in);   // the same buffer begun again: its part is verified
        CHECK(etr_vkn_ncull_stat("v_list_pk") > lp);
        if (round == 0) CHECK_EQ(etr_vkn_ncull_stat("v_list"), lm); else CHECK(etr_vkn_ncull_stat("v_list") > lm);
        if (g_after) g_after(cb, 6);
    }
    g_drop_store = 0;
    CHECK(etr_vkn_ncull_stat("v_id") >= 1); CHECK_EQ(etr_vkn_ncull_stat("v_mis"), 0);
    { etr_vkn_ncull_in wd = in; wd.ib = (uint64_t)(uintptr_t)ib32; wd.isz = 4; wd.count = 3; etr_vkn_ncull_note(6, cb, 1310, &wd); if (g_after) g_after(cb, 6); }
    CHECK_EQ(etr_vkn_ncull_stat("wide"), 1);
    printf("verify identity: identity packets list-checked (%llu), a lost run found, a u32 list past 16 bits counted: as expected\n", (unsigned long long)etr_vkn_ncull_stat("v_id"));
    etr_vkn_ncull_test_reset(1, 1);
}
// [cull5 28.11] the phone (fast38 r4 / r8): CULL=1 white surfaces (floor, weapon, gate) with a clean ledger and CULL_TESTS=0 still white -
// every record had a writer and the kernel's lists were right for the packets that fed them, so nothing checked WHICH surface fed a record.
// CULL=2 now does (etr_vkn_ncull_surf from the twin of W_DrawInd): the surface that draws record r against the pre-pass packet that fed r
// this frame - its own list (same address, or the same indices modulo 2^16 at another address / size) and its position stream; a record fed
// by another surface's list (a wrong slot word, a stale 16 bytes) is ANOTHER SURFACE'S LIST, red.
static void t_surf() {
    etr_vkn_ncull_test_reset(2, 1); etr_vkn_ncull_test_every(1);
    memset(g_arena, 0, 2u << 20);
    uint8_t *s0 = g_arena, *s1 = g_arena + (1u << 20), *vb = g_arena + (8u << 20), *vb2 = g_arena + (8u << 20) + 4096;
    float q[6 * 4] = {0, 0, 5, 1, 1, 0, 5, 1, 0, 1, 5, 1, 2, 2, 5, 1, 3, 2, 5, 1, 2, 3, 5, 1}; memcpy(vb, q, sizeof q);
    uint16_t *ibA = (uint16_t *)(g_arena + (9u << 20)), *ibB = ibA + 64; ibA[0] = 0; ibA[1] = 1; ibA[2] = 2; ibB[0] = 3; ibB[1] = 4; ibB[2] = 5;
    uint32_t *ibA32 = (uint32_t *)(g_arena + (9u << 20) + 4096); ibA32[0] = 0x10000; ibA32[1] = 0x10001; ibA32[2] = 0x10002;   // (A's indices modulo 2^16)
    for (int r = 1; r <= 12; r++) { uint32_t w[5] = {0, 1, (uint32_t)(r * 16), 0, 0}; memcpy(s0 + (size_t)r * 20, w, 20); }
    etr_vkn_ncull_in in{}; in.vs_key = 0x77;
    in.s0 = {(uint64_t)(uintptr_t)s0, 16384 * 20}; in.s1 = {(uint64_t)(uintptr_t)s1, 1u << 20}; in.isz = 2; in.count = 3;
    in.nvn_fmt = 1; in.stride = 16; in.vb = {(uint64_t)(uintptr_t)vb, sizeof q};
    auto rec = [&](int slot) { return (uint64_t)(uintptr_t)(s0 + (size_t)slot * 20); };
    const uint64_t vr[2] = {(uint64_t)(uintptr_t)vb, sizeof q}, vr2[4] = {(uint64_t)(uintptr_t)vb2, 64, (uint64_t)(uintptr_t)vb, sizeof q}, vro[2] = {(uint64_t)(uintptr_t)vb2, 64};
    const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x4c0;
    g_frame = 6000;
    in.word = 3 | 0x4000; in.ib = (uint64_t)(uintptr_t)ibA; etr_vkn_ncull_note(4, cb, 1200, &in);   // surface A feeds slot 3
    in.word = 4; in.ib = (uint64_t)(uintptr_t)ibB; etr_vkn_ncull_note(4, cb, 1200, &in);            // surface B feeds slot 4
    if (g_after) g_after(cb, 4);
    etr_vkn_ncull_surf(rec(3), (uint64_t)(uintptr_t)ibA, 3, 1, (const uint8_t *)vr, 1);     // A draws A's record: its own list, its stream
    etr_vkn_ncull_surf(rec(3), (uint64_t)(uintptr_t)ibA32, 3, 2, (const uint8_t *)vr2, 2);  // the same indices as u32 elsewhere, the stream second
    CHECK_EQ(etr_vkn_ncull_stat("s_chk"), 2); CHECK_EQ(etr_vkn_ncull_stat("s_addr"), 1); CHECK_EQ(etr_vkn_ncull_stat("s_content"), 1);
    CHECK_EQ(etr_vkn_ncull_stat("s_other"), 0); CHECK_EQ(etr_vkn_ncull_stat("s_vb_yes"), 2);
    etr_vkn_ncull_surf(rec(4), (uint64_t)(uintptr_t)ibA, 3, 1, (const uint8_t *)vro, 1);    // A draws B's record (the slot mix-up): caught
    CHECK_EQ(etr_vkn_ncull_stat("s_other"), 1); CHECK_EQ(etr_vkn_ncull_stat("s_vb_no"), 1);
    etr_vkn_ncull_surf(rec(9), (uint64_t)(uintptr_t)ibA, 3, 1, (const uint8_t *)vr, 1);     // nobody fed slot 9 (pending: a feed may follow in its frame)
    CHECK_EQ(etr_vkn_ncull_stat("s_nosrc"), 0);
    g_frame = 6003; etr_vkn_ncull_surf(rec(3), (uint64_t)(uintptr_t)ibA, 3, 1, (const uint8_t *)vr, 1);   // fed three frames ago: not this frame's pair (pending)
    CHECK_EQ(etr_vkn_ncull_stat("s_old"), 0); CHECK_EQ(etr_vkn_ncull_stat("s_chk"), 5);
    g_frame = 6010; etr_vkn_ncull_ledger_flush();   // [cull6] their frames passed without a feed
    CHECK_EQ(etr_vkn_ncull_stat("s_nosrc"), 1); CHECK_EQ(etr_vkn_ncull_stat("s_old"), 1);
    etr_vkn_ncull_surf((uint64_t)(uintptr_t)(g_arena + (12u << 20)), (uint64_t)(uintptr_t)ibA, 3, 1, (const uint8_t *)vr, 1);   // not a record of ours: not checked
    CHECK_EQ(etr_vkn_ncull_stat("s_chk"), 5);
    CHECK_EQ(etr_vkn_ncull_same_list(ibA, 2, ibA32, 4, 3), 1); CHECK_EQ(etr_vkn_ncull_same_list(ibA, 2, ibB, 2, 3), 0);
    etr_vkn_ncull_census();
    etr_vkn_ncull_test_every(16); etr_vkn_ncull_ledger_flush();
    printf("surfaces: own list by address %llu / content %llu, another surface's list %llu, no packet %llu, other frame %llu: as expected\n",
           (unsigned long long)etr_vkn_ncull_stat("s_addr"), (unsigned long long)etr_vkn_ncull_stat("s_content"), (unsigned long long)etr_vkn_ncull_stat("s_other"),
           (unsigned long long)etr_vkn_ncull_stat("s_nosrc"), (unsigned long long)etr_vkn_ncull_stat("s_old"));
}
// [cull6 28.11] the phone (fast38b r9, CULL=2): "fed in another frame" for 90 % of the checked draws, the ledger clean. The engine's ring of
// TWO record buffers (frame N: s0[N & 1], two pairs) and OPAQUE recorded on its own thread AHEAD of the pre-pass draw that feeds the record:
// the slot's last feed at the read is frame N-2's. Here frames 7000.. alternate the pairs, and the shading read comes before the feed in
// even frames (as PARREC / the parallel contexts record them), after it in odd ones: every read is paired with its own frame's feed
// (s_later counts the reads checked at the feed), "another frame" stays 0; a wrong surface read before its feed is still caught; a read no
// feed of its frame meets is "another frame". Then the GPU probe: the record as the GPU left it after the shading pass against the CPU's
// words at the draw - a CPU rewrite of the ring buffer between the draw and the GPU (the suspected white) is CHANGED.
static void t_cull6() {
    etr_vkn_ncull_test_reset(2, 1); etr_vkn_ncull_test_every(1);
    memset(g_arena, 0, 3u << 20);
    uint8_t *s0a = g_arena, *s0b = g_arena + (512u << 10), *s1 = g_arena + (1u << 20), *vb = g_arena + (8u << 20);
    float q[6 * 4] = {0, 0, 5, 1, 1, 0, 5, 1, 0, 1, 5, 1, 2, 2, 5, 1, 3, 2, 5, 1, 2, 3, 5, 1}; memcpy(vb, q, sizeof q);
    uint16_t *ibA = (uint16_t *)(g_arena + (9u << 20)), *ibB = ibA + 64; ibA[0] = 0; ibA[1] = 1; ibA[2] = 2; ibB[0] = 3; ibB[1] = 4; ibB[2] = 5;
    auto setrec = [&](uint8_t *s0, int slot, uint32_t first) { uint32_t w[5] = {0, 1, first, 0, 0}; memcpy(s0 + (size_t)slot * 20, w, 20); };
    etr_vkn_ncull_in in{}; in.vs_key = 0x77; in.s1 = {(uint64_t)(uintptr_t)s1, 1u << 20}; in.isz = 2; in.count = 3;
    in.nvn_fmt = 1; in.stride = 16; in.vb = {(uint64_t)(uintptr_t)vb, sizeof q};
    const uint64_t vr[2] = {(uint64_t)(uintptr_t)vb, sizeof q};
    const VkCommandBuffer cbp[2] = {(VkCommandBuffer)(uintptr_t)0x6a0, (VkCommandBuffer)(uintptr_t)0x6b0};
    uint64_t ser = 1500;
    auto feed = [&](int f, int slot, uint16_t *ib) {   // the pre-pass draw of frame f (its own recording of context 4)
        uint8_t *s0 = f & 1 ? s0b : s0a; setrec(s0, slot, (uint32_t)(16 * slot + (f & 3)));
        in.s0 = {(uint64_t)(uintptr_t)s0, 16384 * 20}; in.word = (uint32_t)slot | 0x4000; in.ib = (uint64_t)(uintptr_t)ib;
        etr_vkn_ncull_note(4, cbp[f & 1], ser, &in);
    };
    auto read = [&](int f, int slot, uint16_t *ib) { uint8_t *s0 = f & 1 ? s0b : s0a; etr_vkn_ncull_surf((uint64_t)(uintptr_t)(s0 + (size_t)slot * 20), (uint64_t)(uintptr_t)ib, 3, 1, (const uint8_t *)vr, 1); };
    for (int f = 0; f < 2; f++) { g_frame = 6990 + (uint64_t)f; ser++; feed(f, 3, ibA); feed(f, 4, ibB); if (g_after) g_after(cbp[f & 1], 4); }   // (both pairs known)
    const uint64_t c0 = etr_vkn_ncull_stat("s_chk");
    for (int f = 2; f < 10; f++) {
        g_frame = 6998 + (uint64_t)f; ser++;
        if (!(f & 1)) { read(f, 3, ibA); read(f, 4, ibB); }   // OPAQUE's thread ahead: read, then the feed
        feed(f, 3, ibA); feed(f, 4, ibB);
        if (f & 1) { read(f, 3, ibA); read(f, 4, ibB); }
        if (g_after) g_after(cbp[f & 1], 4);
    }
    etr_vkn_ncull_ledger_flush();
    CHECK_EQ(etr_vkn_ncull_stat("s_chk") - c0, 16); CHECK_EQ(etr_vkn_ncull_stat("s_old"), 0); CHECK_EQ(etr_vkn_ncull_stat("s_nosrc"), 0);
    CHECK_EQ(etr_vkn_ncull_stat("s_later"), 8); CHECK_EQ(etr_vkn_ncull_stat("s_addr"), 16); CHECK_EQ(etr_vkn_ncull_stat("s_other"), 0);
    CHECK_EQ(etr_vkn_ncull_stat("s_vb_yes"), 16); CHECK_EQ(etr_vkn_ncull_stat("s_vb_no"), 0);
    // a surface drawing B's record, recorded before B's feed: caught at the feed
    g_frame = 7010; ser++; read(12, 4, ibA); feed(12, 4, ibB); if (g_after) g_after(cbp[0], 4);
    CHECK_EQ(etr_vkn_ncull_stat("s_other"), 1); CHECK_EQ(etr_vkn_ncull_stat("s_later"), 9);
    // a read no feed of its frame meets (slot 3 of s0a is next fed two frames later): another frame
    g_frame = 7011; ser++; read(12, 3, ibA);
    g_frame = 7013; ser++; feed(14, 3, ibA); if (g_after) g_after(cbp[0], 4);
    CHECK_EQ(etr_vkn_ncull_stat("s_old"), 1);
    g_frame = 7014; read(14, 5, ibA);   // slot 5: never fed, aged out by the flush
    g_frame = 7020; etr_vkn_ncull_ledger_flush();
    CHECK_EQ(etr_vkn_ncull_stat("s_nosrc"), 1); CHECK_EQ(etr_vkn_ncull_stat("s_old"), 1);
    printf("cull6 pairing: reads recorded before their feed %llu (checked at the feed), own list %llu, another surface %llu, another frame %llu, no feed %llu: as expected\n",
           (unsigned long long)etr_vkn_ncull_stat("s_later"), (unsigned long long)etr_vkn_ncull_stat("s_addr"), (unsigned long long)etr_vkn_ncull_stat("s_other"),
           (unsigned long long)etr_vkn_ncull_stat("s_old"), (unsigned long long)etr_vkn_ncull_stat("s_nosrc"));
    // the GPU probe (context 6 = the shading recorder): the record s0a slot 3 as the GPU left it after the pass
    const VkCommandBuffer cbs = (VkCommandBuffer)(uintptr_t)0x6c0; const uint64_t r3 = (uint64_t)(uintptr_t)(s0a + 3 * 20);
    g_frame = 7030; ser++; feed(16, 3, ibA); if (g_after) g_after(cbp[0], 4);
    uint32_t w[5]; memcpy(w, s0a + 3 * 20, 20); CHECK_EQ(w[0], 3);   // the kernel kept the triangle
    etr_vkn_ncull_shade_probe(6, cbs, 2000, r3, 0, VK_NULL_HANDLE, 0); if (g_after) g_after(cbs, 6);            // drawn, copied: unchanged
    etr_vkn_ncull_shade_probe(6, cbs, 2001, r3, 0, VK_NULL_HANDLE, 0);                                          // the buffer begun again: the first is checked
    CHECK_EQ(etr_vkn_ncull_stat("p_same"), 1); CHECK_EQ(etr_vkn_ncull_stat("p_changed"), 0);
    setrec(s0a, 3, 99);   // the CPU's next use of the ring buffer rewrites the record before the GPU drew it
    if (g_after) g_after(cbs, 6);
    etr_vkn_ncull_shade_probe(6, cbs, 2002, r3, 0, VK_NULL_HANDLE, 0);
    CHECK_EQ(etr_vkn_ncull_stat("p_changed"), 1); CHECK_EQ(etr_vkn_ncull_stat("p_zero_ch"), 1);
    CHECK_EQ(etr_vkn_ncull_stat("p_cpu_nz"), 2);   // (the mock's kernel ran before the draws 2000 / 2001 were recorded: its count 3 is seen on the CPU)
    etr_vkn_ncull_shade_probe(6, cbs, 2003, r3, 0, VK_NULL_HANDLE, 0);   // the previous recording's pass never ended here: not copied (counted)
    CHECK_EQ(etr_vkn_ncull_stat("p_nopass"), 1);
    if (g_after) g_after(cbs, 6);
    { uint32_t k[5] = {6, 1, 99, 0, 0}; memcpy(s0a + 3 * 20, k, 20); }   // a count on the CPU at the draw: an earlier GPU use after the reset
    etr_vkn_ncull_shade_probe(6, cbs, 2004, r3, 0, VK_NULL_HANDLE, 0); if (g_after) g_after(cbs, 6);
    CHECK_EQ(etr_vkn_ncull_stat("p_cpu_nz"), 3);
    etr_vkn_ncull_shade_probe(6, cbs, 2005, r3, 0, VK_NULL_HANDLE, 0);
    CHECK_EQ(etr_vkn_ncull_stat("p_seen"), 6); CHECK_EQ(etr_vkn_ncull_stat("p_same"), 3); CHECK_EQ(etr_vkn_ncull_stat("p_undone"), 0);
    if (g_after) g_after(cbs, 6);
    etr_vkn_ncull_census();
    etr_vkn_ncull_test_every(16); etr_vkn_ncull_ledger_flush();
    printf("cull6 probe: the record after the shading pass as at the draw %llu, CHANGED by a CPU rewrite %llu, no pass end %llu: as expected\n",
           (unsigned long long)etr_vkn_ncull_stat("p_same"), (unsigned long long)etr_vkn_ncull_stat("p_changed"), (unsigned long long)etr_vkn_ncull_stat("p_nopass"));
}
// [cull7 28.11] the phone (fast38c r12-r15): the records are intact after the shading pass (CHANGED 0) yet CULL=1/2 is white. The s1 window
// check: the window right after the kernel (K, the flush), after the shading pass at the draw's binding (S), the pre-pass list on the CPU at the
// note. Clean: paired, the list itself in order (an identity packet keeps every triangle). Then the mechanisms it must name: s1 rewritten
// between the kernel and the shading pass (CHANGED + triangles the pre-pass did not draw), the index buffer bound at another offset (BOUND
// ELSEWHERE), the engine's index list changed between the pre-pass draw's note and the kernel (the kernel's triangles not of the pre-pass
// list, the pre-pass list on the GPU not as at the note), a shading draw without a kernel snapshot of its frame, a slot not sampled.
static void t_cull7() {
    etr_vkn_ncull_test_reset(2, 1); etr_vkn_ncull_test_every(1); etr_vkn_ncull_test_s1every(2);
    memset(g_arena, 0, 3u << 20);
    uint8_t *s0 = g_arena, *s1 = g_arena + (1u << 20), *vb = g_arena + (8u << 20);
    float q[6 * 4] = {0, 0, 5, 1, 1, 0, 5, 1, 0, 1, 5, 1, 2, 2, 5, 1, 3, 2, 5, 1, 2, 3, 5, 1}; memcpy(vb, q, sizeof q);
    uint16_t *ib = (uint16_t *)(g_arena + (9u << 20)); const uint16_t ib0[6] = {0, 1, 2, 3, 4, 5}; memcpy(ib, ib0, sizeof ib0);
    etr_vkn_ncull_in in{}; in.vs_key = 0x77; in.s1 = {(uint64_t)(uintptr_t)s1, 1u << 20}; in.isz = 2; in.count = 6;
    in.nvn_fmt = 1; in.stride = 16; in.vb = {(uint64_t)(uintptr_t)vb, sizeof q}; in.s0 = {(uint64_t)(uintptr_t)s0, 16384 * 20}; in.ib = (uint64_t)(uintptr_t)ib;
    const VkCommandBuffer cbp = (VkCommandBuffer)(uintptr_t)0x7a0, cbs = (VkCommandBuffer)(uintptr_t)0x7c0;
    uint64_t ser = 3000;
    const uint64_t ioff = (uint64_t)(s1 - g_arena);   // the shading draw's index binding: s1 in the pool buffer
    auto feed = [&](int slot, uint32_t first) {
        uint32_t w[5] = {0, 1, first, 0, 0}; memcpy(s0 + (size_t)slot * 20, w, 20);
        in.word = (uint32_t)slot | 0x4000; etr_vkn_ncull_note(4, cbp, ser, &in);
    };
    auto shade = [&](int slot, uint64_t off) {
        etr_vkn_ncull_shade_probe(6, cbs, ser, (uint64_t)(uintptr_t)(s0 + (size_t)slot * 20), (uint64_t)(uintptr_t)s1, POOLBUF, off);
    };
    // 1. clean (slot 2, firstIndex 17: an odd start), and slot 3 not sampled (1 in 2)
    g_frame = 8000; ser++; feed(2, 17); feed(3, 40);
    if (g_after) g_after(cbp, 4);
    CHECK_EQ(etr_vkn_ncull_stat("k_taken"), 1);
    { uint32_t w[5]; memcpy(w, s0 + 2 * 20, 20); CHECK_EQ(w[0], 6); }
    ser++; shade(2, ioff); shade(3, ioff); if (g_after) g_after(cbs, 6);
    etr_vkn_ncull_test_s1check();
    CHECK_EQ(etr_vkn_ncull_stat("w_seen"), 1); CHECK_EQ(etr_vkn_ncull_stat("w_pair"), 1); CHECK_EQ(etr_vkn_ncull_stat("w_ok"), 1);
    CHECK_EQ(etr_vkn_ncull_stat("w_exact"), 1); CHECK_EQ(etr_vkn_ncull_stat("w_changed"), 0); CHECK_EQ(etr_vkn_ncull_stat("w_bound"), 0);
    CHECK_EQ(etr_vkn_ncull_stat("w_fs"), 0); CHECK_EQ(etr_vkn_ncull_stat("k_fk_d"), 0); CHECK_EQ(etr_vkn_ncull_stat("k_kelse"), 0); CHECK_EQ(etr_vkn_ncull_stat("k_pg"), 0);
    // 2. s1 rewritten after the kernel, before the shading pass ends (another kernel / record writing the same piece)
    g_frame = 8002; ser++; feed(2, 17); if (g_after) g_after(cbp, 4);
    { uint16_t *w = (uint16_t *)s1 + 17; w[1] = 9; }   // (index #1 of the run: 1 -> 9)
    ser++; shade(2, ioff); if (g_after) g_after(cbs, 6); etr_vkn_ncull_test_s1check();
    CHECK_EQ(etr_vkn_ncull_stat("w_pair"), 2); CHECK_EQ(etr_vkn_ncull_stat("w_changed"), 1); CHECK_EQ(etr_vkn_ncull_stat("w_chg_ix"), 1);
    CHECK_EQ(etr_vkn_ncull_stat("w_fs"), 1); CHECK_EQ(etr_vkn_ncull_stat("w_fs_t"), 1); CHECK_EQ(etr_vkn_ncull_stat("w_ok"), 1);
    // 3. the draw binds the index buffer at another offset (bytes vs indices, another piece): BOUND ELSEWHERE
    g_frame = 8004; ser++; feed(2, 17); if (g_after) g_after(cbp, 4);
    ser++; shade(2, ioff + 64); if (g_after) g_after(cbs, 6); etr_vkn_ncull_test_s1check();
    CHECK_EQ(etr_vkn_ncull_stat("w_bound"), 1); CHECK_EQ(etr_vkn_ncull_stat("w_changed"), 1);
    // 4. the engine's index list changes between the pre-pass draw (the note) and the kernel
    g_frame = 8006; ser++; feed(2, 17); ib[3] = 7; if (g_after) g_after(cbp, 4); memcpy(ib, ib0, sizeof ib0);
    etr_vkn_ncull_test_s1check();
    CHECK_EQ(etr_vkn_ncull_stat("k_fk_d"), 1); CHECK_EQ(etr_vkn_ncull_stat("k_fk"), 1); CHECK_EQ(etr_vkn_ncull_stat("k_pg"), 1);
    // 5. a shading draw no kernel snapshot of its frame (+-1) meets
    g_frame = 8050; ser++; shade(2, ioff); if (g_after) g_after(cbs, 6); etr_vkn_ncull_test_s1check();
    CHECK_EQ(etr_vkn_ncull_stat("w_nok"), 1); CHECK_EQ(etr_vkn_ncull_stat("w_seen"), 4);
    // 6. OPAQUE recorded ahead: the shading draw before the note, the feed after a present (frame + 1): paired
    g_frame = 8060; ser++; shade(2, ioff); g_frame = 8061; ser++; feed(2, 17); if (g_after) g_after(cbp, 4);
    if (g_after) g_after(cbs, 6);
    etr_vkn_ncull_test_s1check();
    CHECK_EQ(etr_vkn_ncull_stat("w_pair"), 4); CHECK_EQ(etr_vkn_ncull_stat("w_ok"), 2);
    etr_vkn_ncull_census();
    printf("cull7 s1 check: paired %llu, clean %llu, CHANGED %llu, bound elsewhere %llu, drawn triangles not of the pre-pass %llu, kernel's not of the pre-pass %llu, no snapshot %llu: as expected\n",
           (unsigned long long)etr_vkn_ncull_stat("w_pair"), (unsigned long long)etr_vkn_ncull_stat("w_ok"), (unsigned long long)etr_vkn_ncull_stat("w_changed"),
           (unsigned long long)etr_vkn_ncull_stat("w_bound"), (unsigned long long)etr_vkn_ncull_stat("w_fs"), (unsigned long long)etr_vkn_ncull_stat("k_fk_d"),
           (unsigned long long)etr_vkn_ncull_stat("w_nok"));
    etr_vkn_ncull_test_every(16); etr_vkn_ncull_test_s1every(64); etr_vkn_ncull_ledger_flush();
}
// [fast40] 6-byte RGB16_* formats: exact 6-byte fetch (no over-read under ASan) + last vertex N-1 not skipped by CULL=2 verify
static void t_rgb16_exact() {
    uint8_t *b6 = (uint8_t *)malloc(6); CHECK(b6 != nullptr);
    const uint16_t raw[3] = {0x0000u, 0x8000u, 0xffffu}; memcpy(b6, raw, 6);
    float f[4] = {};
    etr_vkn_ncull_ref_fetch(b6, ETR_NC_F_RGB16_UNORM, f);
    CHECK(std::fabs(f[0] - 0.0f) < 1e-6f && std::fabs(f[1] - 32768.0f / 65535.0f) < 1e-5f && std::fabs(f[2] - 1.0f) < 1e-6f && f[3] == 1.0f);
    etr_vkn_ncull_ref_fetch(b6, ETR_NC_F_RGB16_SNORM, f);
    CHECK(f[0] == 0.0f && f[1] == -1.0f && f[3] == 1.0f);
    const uint16_t h3[3] = {0x3c00u, 0x4000u, 0x4200u}; memcpy(b6, h3, 6);
    etr_vkn_ncull_ref_fetch(b6, ETR_NC_F_RGB16F, f);
    CHECK(f[0] == 1.0f && f[1] == 2.0f && f[2] == 3.0f && f[3] == 1.0f);
    free(b6);
    uint8_t *b4 = (uint8_t *)malloc(4); CHECK(b4 != nullptr);
    memcpy(b4, h3, 4); etr_vkn_ncull_ref_fetch(b4, ETR_NC_F_RG16F, f);
    CHECK(f[0] == 1.0f && f[1] == 2.0f && f[2] == 0.0f && f[3] == 1.0f);
    free(b4);
    // verify mode with an exact 6*100 byte R16G16B16_UNORM VB referencing vertex 99 (previously nvx=99 -> 100% c_v_skip)
    etr_vkn_ncull_test_reset(2, 1); etr_vkn_ncull_test_every(1);
    memset(g_arena, 0, 2u << 20);
    uint8_t *s0 = g_arena, *s1 = g_arena + (1u << 20), *vb = g_arena + (8u << 20), *c13 = g_arena + (10u << 20), *c3 = g_arena + (10u << 20) + 4096, *c4 = g_arena + (10u << 20) + 8192;
    setup_blocks(c13, c3, c4, 0);
    const int kind = etr_vkn_ncull_vs_kind(0x2d648f247a14270dull); CHECK(kind > 0);
    const uint16_t (*rt)[2] = nullptr; const int nr = etr_vkn_ncull_vs_rows(kind, &rt); CHECK(nr > 0);
    std::vector<float> rows((size_t)nr * 4, 0.0f);
    for (int r = 0; r < nr; r++) {
        const uint8_t *src = rt[r][0] == 255 ? (g_c1.size() >= (size_t)(rt[r][1] + 1) * 16 ? g_c1.data() : nullptr) : rt[r][0] == 0 ? c3 : rt[r][0] == 1 ? c4 : rt[r][0] == 10 ? c13 : nullptr;
        if (src) memcpy(rows.data() + (size_t)r * 4, src + (size_t)rt[r][1] * 16, 16);
    }
    const uint16_t vtx[3][3] = {{1000, 1000, 32768}, {50000, 1000, 32768}, {1000, 50000, 32768}};
    memcpy(vb + 0 * 6, vtx[0], 6); memcpy(vb + 50 * 6, vtx[1], 6); memcpy(vb + 99 * 6, vtx[2], 6);
    uint16_t *ib = (uint16_t *)(g_arena + (9u << 20)); ib[0] = 0; ib[1] = 50; ib[2] = 99;   // vertex 99 = N - 1
    { uint32_t w[5] = {0, 1, 16, 0, 0}; memcpy(s0 + 1 * 20, w, 20); }
    etr_vkn_ncull_in in{}; in.vs_key = 0x2d648f247a14270dull; in.word = 1 | 0x4000;
    in.s0 = {(uint64_t)(uintptr_t)s0, 16384 * 20}; in.s1 = {(uint64_t)(uintptr_t)s1, 1u << 20};
    in.ib = (uint64_t)(uintptr_t)ib; in.isz = 2; in.count = 3;
    in.nvn_fmt = 4; in.stride = 6; in.vb = {(uint64_t)(uintptr_t)vb, 600};   // exact 6 * 100 bytes (test mock fmt 4 = R16G16B16_UNORM)
    in.rows = rows.data(); in.nrows = (uint32_t)nr; in.screen_w = 1280; in.screen_h = 720;
    in.vp[2] = 1280; in.vp[3] = 720;
    const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x8a0;
    g_frame = 9000; etr_vkn_ncull_note(4, cb, 4000, &in);
    if (g_after) g_after(cb, 4);
    CHECK_EQ(etr_vkn_ncull_stat("v_skip"), 0);
    // reuse slot to trigger verify check
    g_frame = 9002; etr_vkn_ncull_note(4, cb, 4001, &in);
    if (g_after) g_after(cb, 4);
    CHECK_EQ(etr_vkn_ncull_stat("v_skip"), 0); CHECK(etr_vkn_ncull_stat("v_pk") >= 1); CHECK_EQ(etr_vkn_ncull_stat("v_mis"), 0);
    etr_vkn_ncull_test_every(16);
    printf("rgb16_exact: 6-byte fetch + verify vertex N-1 (nvx=100, v_skip=0, v_pkt=1): as expected\n");
}
// [cullperf 29.11] the cost cuts: (1) P3 chunk recorders of the pre-pass keep their batches at their pass ends and the parent dispatches them
// all at the head of its tail - one barrier pair, one bind, the records written as by a per-pass flush; =0 flushes at the chunk's pass end;
// CULL=2 gives every batch its own pair. (2) DM_VK_NATIVE_CULL_MIN: the bar both sides use (index count < 3 x MIN), off at CULL=0.
// (3) chunk threads noting at once (TSan): the per-recorder counters, the shared ledger / pairs, then one tail flush.
static void cp_note(int ctx, VkCommandBuffer cb, uint64_t serial, etr_vkn_ncull_in in, uint32_t slot) { in.word = slot; etr_vkn_ncull_note(ctx, cb, serial, &in); }
struct CpArg { int ctx; VkCommandBuffer cb; etr_vkn_ncull_in in; uint32_t slot0; };
static void *cp_thread(void *a) { CpArg *c = (CpArg *)a; for (uint32_t k = 0; k < 200; k++) cp_note(c->ctx, c->cb, 900, c->in, c->slot0 + k); if (g_after) g_after(c->cb, (uint32_t)c->ctx); return nullptr; }
static void t_cullperf() {
    etr_vkn_ncull_test_reset(1, 1); etr_vkn_ncull_test_cfg(5, 256, 1, 1);
    memset(g_arena, 0, 2u << 20);
    uint8_t *s0 = g_arena, *s1 = g_arena + (1u << 20), *vb = g_arena + (8u << 20);
    float q[3 * 4] = {0, 0, 5, 1, 1, 0, 5, 1, 0, 1, 5, 1}; memcpy(vb, q, sizeof q);
    static uint16_t ib[3] = {0, 1, 2};
    for (uint32_t r = 0; r < 1000; r++) { uint32_t w[5] = {0, 1, 16 + 8 * r, 0, 0}; memcpy(s0 + (size_t)r * 20, w, 20); }
    etr_vkn_ncull_in in{}; in.vs_key = 0x1234;   // (identity packets: every triangle appended - the record count says who dispatched)
    in.s0 = {(uint64_t)(uintptr_t)s0, 16384 * 20}; in.s1 = {(uint64_t)(uintptr_t)s1, 1u << 20}; in.ib = (uint64_t)(uintptr_t)ib; in.isz = 2; in.count = 3;
    in.nvn_fmt = 1; in.stride = 16; in.vb = {(uint64_t)(uintptr_t)vb, sizeof q};
    const int C0 = ETR_CTX_CHUNK0;
    const VkCommandBuffer cA = (VkCommandBuffer)(uintptr_t)0x2a0, cB = (VkCommandBuffer)(uintptr_t)0x2b0, tail = (VkCommandBuffer)(uintptr_t)0x2c0;
    auto cnt = [&](uint32_t r) { uint32_t w; memcpy(&w, s0 + (size_t)r * 20, 4); return w; };
    cp_note(C0, cA, 700, in, 1); cp_note(C0, cA, 700, in, 2); cp_note(C0 + 1, cB, 701, in, 3);
    const uint64_t b0 = g_barriers, n0 = g_binds, d0 = etr_vkn_ncull_stat("disp");
    if (g_after) { g_after(cA, (uint32_t)C0); g_after(cB, (uint32_t)(C0 + 1)); }   // the chunks' pass ends: kept
    CHECK(etr_vkn_ncull_pending(C0) && etr_vkn_ncull_pending(C0 + 1)); CHECK_EQ(cnt(1), 0); CHECK_EQ(g_barriers, b0);
    const uint32_t ch[3] = {(uint32_t)C0, (uint32_t)(C0 + 1), (uint32_t)(C0 + 2)};
    CHECK_EQ(etr_vkn_ncull_chunks_flush(5, ch, 3, tail), 2);
    CHECK_EQ(cnt(1), 3); CHECK_EQ(cnt(2), 3); CHECK_EQ(cnt(3), 3);
    CHECK_EQ(g_barriers - b0, 2); CHECK_EQ(g_binds - n0, 1); CHECK_EQ(etr_vkn_ncull_stat("disp") - d0, 2);
    CHECK(!etr_vkn_ncull_pending(C0) && !etr_vkn_ncull_pending(C0 + 1));
    CHECK_EQ(etr_vkn_ncull_stat("chunks_flush"), 1); CHECK_EQ(etr_vkn_ncull_stat("chunks_disp"), 2);
    { const uint16_t *l = (const uint16_t *)s1 + 16 + 8 * 3; CHECK(l[0] == 0 && l[1] == 1 && l[2] == 2); }
    CHECK_EQ(etr_vkn_ncull_chunks_flush(5, ch, 3, tail), 0);   // (nothing pending: no commands)
    // =0: the chunk's pass end dispatches at once (the old placement)
    etr_vkn_ncull_test_cfg(5, 256, 0, 1);
    cp_note(C0, cA, 702, in, 4); if (g_after) g_after(cA, (uint32_t)C0); CHECK_EQ(cnt(4), 3); CHECK(!etr_vkn_ncull_pending(C0));
    // CULL=2: a pair of barriers per batch
    etr_vkn_ncull_test_reset(2, 1); etr_vkn_ncull_test_cfg(5, 256, 1, 1);
    cp_note(C0, cA, 703, in, 5); cp_note(C0 + 1, cB, 704, in, 6);
    if (g_after) { g_after(cA, (uint32_t)C0); g_after(cB, (uint32_t)(C0 + 1)); }
    const uint64_t b1 = g_barriers;
    CHECK_EQ(etr_vkn_ncull_chunks_flush(5, ch, 2, tail), 2); CHECK(g_barriers - b1 >= 4); CHECK_EQ(cnt(5), 3); CHECK_EQ(cnt(6), 3);
    // the bar: index count < 3 x MIN, counted for the recorder; off at MIN 0 and at CULL=0
    etr_vkn_ncull_test_reset(1, 1); etr_vkn_ncull_test_cfg(5, 256, 1, 1);
    CHECK_EQ(etr_vkn_ncull_small(5, 765), 1); CHECK_EQ(etr_vkn_ncull_small(5, 768), 0); CHECK_EQ(etr_vkn_ncull_small(-1, 3), 1);
    CHECK_EQ(etr_vkn_ncull_stat("small"), 1); CHECK_EQ(etr_vkn_ncull_stat("small_t"), 255);
    { static uint8_t geo[0x148 * 3]; const uint32_t c3[3] = {900, 300, 900}; for (int k = 0; k < 3; k++) memcpy(geo + 0x148 * k + 0xc4, &c3[k], 4);
      CHECK_EQ(etr_vkn_ncull_small_run(geo, 3), 1); CHECK_EQ(etr_vkn_ncull_small_run(geo, 1), 0); CHECK_EQ(etr_vkn_ncull_small_run(geo + 0x148 * 2, 1), 0); }   // (a run: any surface below)
    etr_vkn_ncull_test_cfg(5, 0, 1, 1); CHECK_EQ(etr_vkn_ncull_small(5, 3), 0);
    etr_vkn_ncull_test_reset(0, 1); etr_vkn_ncull_test_cfg(5, 256, 1, 1); CHECK_EQ(etr_vkn_ncull_small(5, 3), 0);
    // three chunk threads at once, then the tail
    etr_vkn_ncull_test_reset(1, 1); etr_vkn_ncull_test_cfg(5, 256, 1, 1);
    for (uint32_t r = 0; r < 1000; r++) { uint32_t w[5] = {0, 1, 16 + 8 * r, 0, 0}; memcpy(s0 + (size_t)r * 20, w, 20); }
    CpArg a[3]; pthread_t th[3];
    for (int k = 0; k < 3; k++) { a[k].ctx = C0 + k; a[k].cb = (VkCommandBuffer)(uintptr_t)(0x300 + 0x10 * k); a[k].in = in; a[k].slot0 = 10 + 200 * (uint32_t)k; pthread_create(&th[k], nullptr, cp_thread, &a[k]); }
    for (int k = 0; k < 3; k++) pthread_join(th[k], nullptr);
    CHECK_EQ(etr_vkn_ncull_stat("noted"), 600);
    CHECK_EQ(etr_vkn_ncull_chunks_flush(5, ch, 3, tail), 3);
    int ok = 1; for (uint32_t r = 10; r < 610; r++) ok &= cnt(r) == 3;
    CHECK(ok);
    etr_vkn_ncull_test_cfg(7, 256, 1, 1);   // (the rest of the run: the GS's three tests, as the older cases expect)
    etr_vkn_ncull_census();
    printf("cullperf: chunk batches kept at their pass ends and dispatched in the tail (one barrier pair, one bind), =0 at the pass end, CULL=2 a pair each, the MIN bar, three chunk threads: as expected\n");
}
int main() {
    g_arena = (uint8_t *)aligned_alloc(4096, ARENA);
    g_dev.dev = (VkDevice)(uintptr_t)0x5; g_dev.phys = (VkPhysicalDevice)(uintptr_t)0x6; g_dev.props.apiVersion = VK_API_VERSION_1_1;
    setenv("DM_VK_NATIVE_CULL", "1", 1);
    t_pure();
    t_layout();
    load_c1();
    setenv("DM_VK_NATIVE_CULL_TESTS", "7", 1);   // [cullperf 29.11] (the cases below expect the GS's three tests; the default is 5)
    etr_vkn_ncull_install();
    CHECK_EQ(etr_vkn_ncull_writer(), 1); CHECK_EQ(etr_vkn_ncull_mode(), 1);
    t_engine(0);
    t_paths();
    t_split();   // [3.15б fix 27.11]
    t_ledger(); t_strip(); t_verify_identity();   // [cull3 28.11]
    t_safety();   // [cull4 28.11]
    t_surf();     // [cull5 28.11]
    t_cull6();    // [cull6 28.11]
    t_cull7();    // [cull7 28.11]
    t_rgb16_exact();   // [fast40]
    t_cullperf();      // [cullperf 29.11]
    t_kinds();
    t_engine(1);
    etr_vkn_ncull_census();
    free(g_arena);
    printf("etr_vkn_ncull_test: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
