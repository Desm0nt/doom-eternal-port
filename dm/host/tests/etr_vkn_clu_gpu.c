// [ETERNAL route B, roadmap 5.6 2.12] Our cluster binning (dm/host/hle_etr_vkn_clu_bin.comp) against the game's translated module
// (tilerasterbincompute 5ffdc1511671ad21, the raw translation: on a 32-lane GPU its warp code runs as on the Switch) on a REAL Vulkan GPU
// (the owner's PC: RTX 3090), the same inputs, every output word compared. Not part of the host suites (they have no GPU): a tool.
//
// Inputs: synthetic frames from a seeded generator - a tile grid, clipped hexahedra (random vertices around the screen, random side /
// edge nibble lists with terminators, random facing bits, zero-width tiles, out-of-range vertex indices), bucket entries of all 7 sizes,
// light frusta (spheres, some without), two depth maps per kind, a support block with and without a resolution scale. Both modules see
// the same descriptors; the four outputs (decal bits s10, light bits s12, visible lights s14, box bits s15) start from the same random
// words and are compared word by word.
//
// Build (Windows, x64 Native Tools / vcvars64): cl /O2 /I<SDK>\Include etr_vkn_clu_gpu.c /link <SDK>\Lib\vulkan-1.lib
// Run: etr_vkn_clu_gpu <raw module .spv> [seeds] [our .spv instead of the built-in one]   (exit 0 = every word equal)
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <vulkan/vulkan.h>

static const uint32_t k_mine[] = {
#include "../hle_etr_vkn_clu_bin.inc"
};

#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "%s:%d %s = %d\n", __FILE__, __LINE__, #x, (int)r_); exit(3); } } while (0)
static VkInstance g_in; static VkPhysicalDevice g_pd; static VkDevice g_dev; static VkQueue g_q; static uint32_t g_qf;
static VkCommandPool g_cp; static VkPhysicalDeviceMemoryProperties g_mp;

static uint64_t g_rng;
static uint32_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return (uint32_t)(g_rng >> 11); }
static float frnd(float a, float b) { return a + (b - a) * (float)(rnd() & 0xffffff) / 16777216.0f; }
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static uint32_t memtype(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g_mp.memoryTypeCount; i++) if ((bits >> i & 1) && (g_mp.memoryTypes[i].propertyFlags & want) == want) return i;
    fprintf(stderr, "no memory type\n"); exit(3);
}
typedef struct { VkBuffer b; VkDeviceMemory m; void *p; uint64_t n; } buf_t;
static buf_t mkbuf(uint64_t n, VkBufferUsageFlags u) {
    buf_t r = {0}; r.n = n;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, n, u | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
    CK(vkCreateBuffer(g_dev, &bi, NULL, &r.b));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_dev, r.b, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, memtype(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    CK(vkAllocateMemory(g_dev, &ai, NULL, &r.m)); CK(vkBindBufferMemory(g_dev, r.b, r.m, 0)); CK(vkMapMemory(g_dev, r.m, 0, n, 0, &r.p));
    memset(r.p, 0, n);
    return r;
}
typedef struct { VkImage i; VkDeviceMemory m; VkImageView v; } img_t;
enum { TW = 64, TH = 64 };
static VkCommandBuffer once_begin(void) {
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb; CK(vkAllocateCommandBuffers(g_dev, &ai, &cb));
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CK(vkBeginCommandBuffer(cb, &bi)); return cb;
}
static void once_end(VkCommandBuffer cb) {
    CK(vkEndCommandBuffer(cb));
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    CK(vkQueueSubmit(g_q, 1, &si, VK_NULL_HANDLE)); CK(vkQueueWaitIdle(g_q)); vkFreeCommandBuffers(g_dev, g_cp, 1, &cb);
}
static img_t mkimg(const float *texels) {   // R32F TW x TH, GENERAL
    img_t r;
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ii.imageType = VK_IMAGE_TYPE_2D; ii.format = VK_FORMAT_R32_SFLOAT;
    ii.extent = (VkExtent3D){TW, TH, 1}; ii.mipLevels = 1; ii.arrayLayers = 1; ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    CK(vkCreateImage(g_dev, &ii, NULL, &r.i));
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(g_dev, r.i, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, memtype(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    CK(vkAllocateMemory(g_dev, &ai, NULL, &r.m)); CK(vkBindImageMemory(g_dev, r.i, r.m, 0));
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = r.i; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = VK_FORMAT_R32_SFLOAT;
    vi.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    CK(vkCreateImageView(g_dev, &vi, NULL, &r.v));
    buf_t st = mkbuf(TW * TH * 4, 0); memcpy(st.p, texels, TW * TH * 4);
    VkCommandBuffer cb = once_begin();
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = r.i; b.subresourceRange = vi.subresourceRange;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkBufferImageCopy c = {0}; c.imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; c.imageExtent = (VkExtent3D){TW, TH, 1};
    vkCmdCopyBufferToImage(cb, st.b, r.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    once_end(cb);
    return r;
}

// ---------------------------------------------------------------- the frame (inputs of one dispatch)
enum { NSB = 16, POOLN = 16, NHEX = 2048, NLIGHT = 1024 };
static const uint32_t k_sb_slot[NSB] = {0x50240, 0x5029a, 0x50312, 0x50244, 0x5029e, 0x50316, 0x5022c, 0x5028c, 0x50306, 0x5028a, 0x50228, 0x50254, 0x50288, 0x50256, 0x50320, 0x50302};
static const uint64_t k_sb_bytes[NSB] = {256, 256, 256, 7u * 2048 * 32 * 4, 7u * 1024 * 32 * 4, 7u * 2048 * 32 * 4, NHEX * 240 + 4096, NHEX * 240 + 4096, NHEX * 240 + 4096,
                                         NHEX * 80, 4u << 20, NHEX * 4, 4u << 20, NHEX * 4, 1u << 16, 1u << 16};
static const int k_out[4] = {10, 12, 14, 15};
typedef struct { buf_t c5, c1, sup, sb[NSB]; img_t dA, dB, pool[4]; } frame_t;

static void put_word(uint32_t *c5, uint32_t slotword, uint32_t v) { c5[slotword & 0xffff] = v; }

static void gen_hex(uint8_t *h, int grid_w, int grid_h, int mode) {   // one clipped hexahedron (240 bytes)
    uint32_t *u = (uint32_t *)h; float *f = (float *)h;
    const uint32_t l = rnd() % grid_w, t = rnd() % grid_h;
    u[0] = l; u[1] = t; u[2] = rnd() % 4 == 0 ? 0 : 1 + rnd() % (grid_w - l); u[3] = rnd() % 4 == 0 ? 0 : 1 + rnd() % (grid_h - t);
    u[4] = l / 8; u[5] = t / 8; u[6] = 1 + rnd() % 3; u[7] = rnd();   // edgeFacing: 15 x 2 bits
    for (int s = 0; s < 6; s++) {   // vertexIndices: nibbles 0..7, a 0xF terminator somewhere; nibble 0 = 0xF skips the side
        uint32_t w = 0; const int len = 2 + rnd() % 6;
        for (int k = 0; k < 8; k++) w |= (uint32_t)(k < len ? (mode && rnd() % 9 == 0 ? 10 + rnd() % 6 : rnd() % 10) : 15) << (4 * k);
        if (rnd() % 5 == 0) w |= 15;
        if (rnd() % 3 == 0) w = (w & 0x0fffffffu) | (uint32_t)(rnd() % 10) << 28;
        u[8 + s] = w;
    }
    for (int k = 0; k < 4; k++) {   // edgeIndices: bytes (v1 | v2 << 4), a 0xFF terminator at some edge
        uint32_t w = 0; for (int b = 0; b < 4; b++) w |= (uint32_t)((rnd() % 10) | (rnd() % 10) << 4) << (8 * b);
        u[14 + k] = w;
    }
    const int ends = 3 + rnd() % 13; if (ends < 15) ((uint8_t *)&u[14])[ends] = rnd() % 2 ? 0xff : 0x0f | (uint8_t)((rnd() % 10) << 4);
    const float cx = frnd(-0.2f, 1.2f), cy = frnd(-0.2f, 1.2f), r = frnd(0.001f, mode ? 0.6f : 0.2f);
    for (int k = 0; k < 10; k++) {   // vertices (x, y screen 0..1, z depth), 16 bytes apart from byte 80
        float *v = f + 20 + 4 * k;
        v[0] = cx + frnd(-r, r); v[1] = cy + frnd(-r, r); v[2] = frnd(0.0f, 1.0f);
        if (rnd() % 23 == 0) v[0] = v[1];   // a vertical / degenerate edge now and then
        if (rnd() % 31 == 0) v[2] = -1e30f;
        v[3] = 0;
    }
}
static void gen_frame(frame_t *F, int scale) {
    const int grid_w = 40, grid_h = 23, coarse_w = 5, coarse_h = 3, coarse = coarse_w * coarse_h;
    uint32_t *c5 = F->c5.p; memset(c5, 0, F->c5.n);
    for (int i = 0; i < NSB; i++) {   // the address table: low word, high word, size
        put_word(c5, k_sb_slot[i], 0x40000000u + (uint32_t)i * 0x01000000u); put_word(c5, k_sb_slot[i] + 1, 0x11);
    }
    for (int t = 0; t < 3; t++)   // the checked buffers' sizes: the whole buffer, or (every third frame) shorter: the checks answer 0 past it
        put_word(c5, t == 0 ? 139 * 4 + 2 : t == 1 ? 163 * 4 + 2 : 194 * 4, rnd() % 3 == 0 ? NHEX * 240 - rnd() % (NHEX * 60) : NHEX * 240 + 64);
    float *c5f = (float *)c5;
    c5f[227 * 4 + 2] = (float)grid_w + (rnd() % 2 ? 0.0f : 0.37f); c5f[227 * 4 + 3] = (float)grid_h + (rnd() % 2 ? 0.0f : 0.5f);   // max screen bin tiles x / y
    c5[230 * 4 + 3] = grid_w; c5[231 * 4 + 3] = coarse; c5[230 * 4 + 2] = grid_w * grid_h; c5[231 * 4 + 2] = 16 + rnd() % 64;
    c5f[98 * 4 + 2] = frnd(0.0001f, 0.01f); c5f[98 * 4 + 3] = frnd(0.5f, 4.0f);                                  // linear depth
    for (int i = 204 * 4; i < 206 * 4; i++) c5f[i] = frnd(-1.0f, 1.0f);                                          // bin tile frustum steps
    for (int i = 215 * 4; i < 219 * 4; i++) c5f[i] = frnd(-2.0f, 2.0f);                                          // view vectors, origin
    const int cam = rnd() % 3 != 0;   // two frames of three: a real camera (an orthonormal basis, the bin tiles spanning the view), lights around it
    float fw[3], lf[3], up[3], vo[3];
    if (cam) {
        for (;;) { for (int k = 0; k < 3; k++) { fw[k] = frnd(-1, 1); up[k] = frnd(-1, 1); }
                   const float n = sqrtf(fw[0] * fw[0] + fw[1] * fw[1] + fw[2] * fw[2]); if (n < 0.2f) continue; for (int k = 0; k < 3; k++) fw[k] /= n;
                   const float d = up[0] * fw[0] + up[1] * fw[1] + up[2] * fw[2]; for (int k = 0; k < 3; k++) up[k] -= d * fw[k];
                   const float m = sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]); if (m < 0.2f) continue; for (int k = 0; k < 3; k++) up[k] /= m; break; }
        lf[0] = up[1] * fw[2] - up[2] * fw[1]; lf[1] = up[2] * fw[0] - up[0] * fw[2]; lf[2] = up[0] * fw[1] - up[1] * fw[0];
        for (int k = 0; k < 3; k++) vo[k] = frnd(-5, 5);
        c5f[215 * 4 + 0] = fw[0]; c5f[215 * 4 + 1] = fw[1]; c5f[215 * 4 + 2] = fw[2]; c5f[215 * 4 + 3] = lf[0]; c5f[216 * 4 + 0] = lf[1]; c5f[216 * 4 + 1] = lf[2];
        c5f[216 * 4 + 2] = vo[0]; c5f[216 * 4 + 3] = vo[1]; c5f[217 * 4 + 0] = vo[2]; c5f[218 * 4 + 0] = up[0]; c5f[218 * 4 + 1] = up[1]; c5f[218 * 4 + 2] = up[2];
        const float tx = frnd(0.5f, 1.2f), ty = tx * 0.5625f;   // tan of the half angles
        c5f[204 * 4 + 3] = -ty; c5f[204 * 4 + 1] = 2 * ty / grid_h; c5f[204 * 4 + 2] = -tx; c5f[205 * 4 + 0] = 2 * tx / grid_w;
        c5f[98 * 4 + 2] = frnd(0.0001f, 0.01f); c5f[98 * 4 + 3] = frnd(0.05f, 0.5f);
    }
    c5[207 * 4 + 3] = 1; c5[254 * 4 + 2] = 2; c5[254 * 4 + 3] = 3;                                              // sampler 1, depth maps 2 / 3
    float *c1 = F->c1.p; c1[0] = 1e30f; c1[1] = -1e30f;
    float *sup = F->sup.p; sup[48 + 4] = scale ? 0.5f : 1.0f; sup[48 + 8] = scale ? 0.75f : 1.0f;                 // _m5[1] / _m5[2] (std140: 16 bytes apart from 192)
    for (int t = 0; t < 3; t++) {
        uint32_t *cnt = F->sb[t].p, *bk = F->sb[3 + t].p; const uint32_t cap = t == 1 ? 1024 : 2048;
        for (uint32_t y = 0; y < 7; y++) {
            const uint32_t n = rnd() % 300;
            cnt[y * 4] = n;
            for (uint32_t e = 0; e < n; e++) {
                const uint32_t hex = rnd() % (t == 1 ? NLIGHT : NHEX), cx = rnd() % coarse_w, cy = rnd() % coarse_h, st = rnd() % 64;
                bk[(cap * coarse * y + e) & 0x3fffffffu] = hex | st << 11 | cx << 17 | cy << 24;
            }
        }
        uint8_t *hx = F->sb[6 + t].p;
        for (int i = 0; i < NHEX; i++) gen_hex(hx + 240 * i, grid_w, grid_h, rnd() % 4 == 0);
    }
    float *fr = F->sb[9].p;
    for (int i = 0; i < NHEX; i++) {
        float *q = fr + 20 * i; for (int k = 0; k < 16; k++) q[k] = frnd(-1, 1);
        q[16] = frnd(-3, 3); q[17] = frnd(-3, 3); q[18] = frnd(-3, 3); q[19] = rnd() % 5 == 0 ? -1.0f : frnd(0.01f, 3.0f);
        if (cam) {   // a sphere in front of the camera, somewhere around the view (inside it, at its sides, behind the depth range)
            const float dist = frnd(0.05f, 60.0f), a = frnd(-1.3f, 1.3f) * dist, b = frnd(-1.0f, 1.0f) * dist;
            for (int k = 0; k < 3; k++) q[16 + k] = vo[k] + fw[k] * dist + up[k] * a * 0.6f + lf[k] * b;
            q[19] = rnd() % 7 == 0 ? -1.0f : dist * frnd(0.005f, 0.6f);
        }
    }
    uint32_t *li = F->sb[11].p, *wl = F->sb[13].p; for (int i = 0; i < NHEX; i++) { li[i] = rnd() % NLIGHT; wl[i] = rnd() % 4096; }
}
static void fill_depth(float *d, int kind) {
    for (int i = 0; i < TW * TH; i++) d[i] = kind == 0 ? frnd(0.0f, 0.6f) : frnd(0.4f, 1.0f);
    if (kind == 2) for (int i = 0; i < TW * TH; i += 7) d[i] = 0.0f;
}

// ---------------------------------------------------------------- pipelines
static uint32_t *load_spv(const char *path, size_t *nw) {
    FILE *f = fopen(path, "rb"); if (!f) { fprintf(stderr, "cannot open %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *w = malloc(n); if (fread(w, 1, n, f) != (size_t)n) exit(2); fclose(f); *nw = n / 4; return w;
}
static void shrink_pools(uint32_t *w, size_t n) {   // OpConstant <type> <id> 65536 (only the two pool array lengths) -> POOLN
    for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16, op = w[i] & 0xffff; if (op == 43 && c == 4 && w[i + 3] == 65536) w[i + 3] = POOLN; i += c ? c : 1; }
}
static VkDescriptorSetLayout g_dsl; static VkPipelineLayout g_pl;
static void layout_make(void) {
    VkDescriptorSetLayoutBinding b[24]; uint32_t n = 0;
    b[n++] = (VkDescriptorSetLayoutBinding){5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    for (int i = 0; i < NSB; i++) b[n++] = (VkDescriptorSetLayoutBinding){11 + 6 * i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    b[n++] = (VkDescriptorSetLayoutBinding){107, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    b[n++] = (VkDescriptorSetLayoutBinding){113, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    b[n++] = (VkDescriptorSetLayoutBinding){119, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, POOLN, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    b[n++] = (VkDescriptorSetLayoutBinding){125, VK_DESCRIPTOR_TYPE_SAMPLER, POOLN, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    b[n++] = (VkDescriptorSetLayoutBinding){131, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    b[n++] = (VkDescriptorSetLayoutBinding){137, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, n, b};
    CK(vkCreateDescriptorSetLayout(g_dev, &li, NULL, &g_dsl));
    VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pi.setLayoutCount = 1; pi.pSetLayouts = &g_dsl;
    CK(vkCreatePipelineLayout(g_dev, &pi, NULL, &g_pl));
}
static VkPipeline pipe_make(uint32_t *w, size_t n) {
    shrink_pools(w, n);
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, n * 4, w}; VkShaderModule m; CK(vkCreateShaderModule(g_dev, &mi, NULL, &m));
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO}; ci.layout = g_pl;
    ci.stage = (VkPipelineShaderStageCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", NULL};
    VkPipeline p; CK(vkCreateComputePipelines(g_dev, VK_NULL_HANDLE, 1, &ci, NULL, &p)); return p;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <5ffdc1511671ad21.raw.spv> [seeds] [our .spv]\n", argv[0]); return 2; }
    const int seeds = argc > 2 ? atoi(argv[2]) : 8;
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "clu", 1, NULL, 0, VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app};
    CK(vkCreateInstance(&ici, NULL, &g_in));
    uint32_t np = 8; VkPhysicalDevice pds[8]; CK(vkEnumeratePhysicalDevices(g_in, &np, pds));
    g_pd = pds[0];
    for (uint32_t i = 0; i < np; i++) { VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(pds[i], &p); if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { g_pd = pds[i]; break; } }
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(g_pd, &pp);
    VkPhysicalDeviceSubgroupProperties sg = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES}; VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &sg};
    vkGetPhysicalDeviceProperties2(g_pd, &p2);
    printf("GPU: %s, subgroup %u\n", pp.deviceName, sg.subgroupSize);
    if (sg.subgroupSize != 32) printf("WARNING: the raw module's warp code wants 32 lanes\n");
    vkGetPhysicalDeviceMemoryProperties(g_pd, &g_mp);
    uint32_t nq = 16; VkQueueFamilyProperties qf[16]; vkGetPhysicalDeviceQueueFamilyProperties(g_pd, &nq, qf);
    for (g_qf = 0; g_qf < nq && !(qf[g_qf].queueFlags & VK_QUEUE_COMPUTE_BIT); g_qf++) {}
    const float pr = 1; VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, g_qf, 1, &pr};
    VkPhysicalDeviceFeatures ft = {0}; ft.shaderSampledImageArrayDynamicIndexing = VK_TRUE; ft.shaderStorageBufferArrayDynamicIndexing = VK_TRUE;
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qi; dci.pEnabledFeatures = &ft;
    CK(vkCreateDevice(g_pd, &dci, NULL, &g_dev)); vkGetDeviceQueue(g_dev, g_qf, 0, &g_q);
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, g_qf}; CK(vkCreateCommandPool(g_dev, &cpi, NULL, &g_cp));
    layout_make();
    size_t na; uint32_t *wa = load_spv(argv[1], &na);
    size_t nb = sizeof k_mine / 4; uint32_t *wb;
    if (argc > 3) wb = load_spv(argv[3], &nb);   // another build of ours (mutation checks of this tool)
    else { wb = malloc(sizeof k_mine); memcpy(wb, k_mine, sizeof k_mine); }
    VkPipeline pipe[2] = {pipe_make(wa, na), pipe_make(wb, nb)};
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; si.magFilter = si.minFilter = VK_FILTER_NEAREST; si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler smp; CK(vkCreateSampler(g_dev, &si, NULL, &smp));
    VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 40}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2 * POOLN}};
    VkDescriptorPoolSize ps2 = {VK_DESCRIPTOR_TYPE_SAMPLER, 2 * POOLN};
    VkDescriptorPoolSize all[5] = {ps[0], ps[1], ps[2], ps[3], ps2};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT, 2, 5, all};
    VkDescriptorPool dp; CK(vkCreateDescriptorPool(g_dev, &dpi, NULL, &dp));

    frame_t F; memset(&F, 0, sizeof F);
    F.c5 = mkbuf(65536, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT); F.c1 = mkbuf(65536, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT); F.sup = mkbuf(1392, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    for (int i = 0; i < NSB; i++) F.sb[i] = mkbuf(k_sb_bytes[i], VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    buf_t outs[2][4]; for (int k = 0; k < 2; k++) for (int o = 0; o < 4; o++) outs[k][o] = mkbuf(k_sb_bytes[k_out[o]], VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    float *tx = malloc(TW * TH * 4);
    int bad_total = 0; uint64_t words_total = 0, bits_total[4] = {0};
    uint32_t *pre[4]; for (int o = 0; o < 4; o++) pre[o] = malloc(outs[0][o].n);
    for (int seed = 1; seed <= seeds; seed++) {
        g_rng = 0x9e3779b97f4a7c15ull * (uint64_t)seed + 1;
        gen_frame(&F, seed & 1);
        img_t im[6]; for (int k = 0; k < 6; k++) { fill_depth(tx, k % 3); im[k] = mkimg(tx); }
        for (int o = 0; o < 4; o++) { uint32_t *a = outs[0][o].p; for (uint64_t i = 0; i < outs[0][o].n / 4; i++) a[i] = rnd() % 7 == 0 ? rnd() : 0; memcpy(outs[1][o].p, a, outs[0][o].n); memcpy(pre[o], a, outs[0][o].n); }
        VkDescriptorSet ds[2];
        for (int k = 0; k < 2; k++) {
            VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1, &g_dsl}; CK(vkAllocateDescriptorSets(g_dev, &ai, &ds[k]));
            VkWriteDescriptorSet w[24]; VkDescriptorBufferInfo bi[24]; VkDescriptorImageInfo ii[2], pi[POOLN], si2[POOLN]; uint32_t n = 0;
            memset(w, 0, sizeof w);
#define WB(bind, type, buf) do { bi[n] = (VkDescriptorBufferInfo){(buf).b, 0, (buf).n}; w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[n].dstSet = ds[k]; w[n].dstBinding = (bind); \
                                 w[n].descriptorCount = 1; w[n].descriptorType = (type); w[n].pBufferInfo = &bi[n]; n++; } while (0)
            WB(5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, F.sup); WB(131, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, F.c5); WB(137, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, F.c1);
            for (int i = 0; i < NSB; i++) {
                int o = -1; for (int q = 0; q < 4; q++) if (k_out[q] == i) o = q;
                WB(11 + 6 * i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, o >= 0 ? outs[k][o] : F.sb[i]);
            }
            for (int c = 0; c < 2; c++) {
                ii[c] = (VkDescriptorImageInfo){smp, im[c].v, VK_IMAGE_LAYOUT_GENERAL};
                w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[n].dstSet = ds[k]; w[n].dstBinding = c ? 113 : 107; w[n].descriptorCount = 1;
                w[n].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[n].pImageInfo = &ii[c]; n++;
            }
            for (int p = 0; p < POOLN; p++) { pi[p] = (VkDescriptorImageInfo){VK_NULL_HANDLE, im[2 + (p & 3)].v, VK_IMAGE_LAYOUT_GENERAL}; si2[p] = (VkDescriptorImageInfo){smp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED}; }
            w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[n].dstSet = ds[k]; w[n].dstBinding = 119; w[n].descriptorCount = POOLN; w[n].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; w[n].pImageInfo = pi; n++;
            w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[n].dstSet = ds[k]; w[n].dstBinding = 125; w[n].descriptorCount = POOLN; w[n].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; w[n].pImageInfo = si2; n++;
            vkUpdateDescriptorSets(g_dev, n, w, 0, NULL);
        }
        uint32_t maxcnt = 0; for (int t = 0; t < 3; t++) for (int y = 0; y < 7; y++) { const uint32_t c = ((uint32_t *)F.sb[t].p)[y * 4] << y; if (c > maxcnt) maxcnt = c; }
        for (int k = 0; k < 2; k++) {
            VkCommandBuffer cb = once_begin();
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe[k]);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_pl, 0, 1, &ds[k], 0, NULL);
            vkCmdDispatch(cb, (maxcnt + 63) / 64 + 1, 7, 3);
            once_end(cb);
        }
        int bad = 0;
        for (int o = 0; o < 4; o++) {
            const uint32_t *a = outs[0][o].p, *b = outs[1][o].p; uint64_t nd = 0, bits = 0;
            for (uint64_t i = 0; i < outs[0][o].n / 4; i++) {
                if (a[i] != b[i]) { if (nd < 4) printf("  seed %d s%d word %llu: game %08x ours %08x\n", seed, k_out[o], (unsigned long long)i, a[i], b[i]); nd++; }
                uint32_t x = a[i] & ~pre[o][i]; while (x) { bits++; x &= x - 1; }   // bits the game's module added
            }
            words_total += outs[0][o].n / 4; bits_total[o] += bits;
            if (nd) { printf("seed %d: s%d %llu words differ\n", seed, k_out[o], (unsigned long long)nd); bad++; }
        }
        printf("seed %d (scale %d): %s\n", seed, seed & 1, bad ? "DIFFER" : "equal");
        bad_total += bad;
        vkFreeDescriptorSets(g_dev, dp, 2, ds);
        for (int k2 = 0; k2 < 6; k2++) { vkDestroyImageView(g_dev, im[k2].v, NULL); vkDestroyImage(g_dev, im[k2].i, NULL); vkFreeMemory(g_dev, im[k2].m, NULL); }
    }
    printf("%d frames, %llu output words compared, bits the game's module set: decals %llu, lights %llu, visible lights %llu, boxes %llu: %s\n", seeds,
           (unsigned long long)words_total, (unsigned long long)bits_total[0], (unsigned long long)bits_total[1], (unsigned long long)bits_total[2], (unsigned long long)bits_total[3],
           bad_total ? "DIFFER" : "ALL EQUAL");
    return bad_total ? 1 : 0;
}
