// [ETERNAL route B] Host test of package 2.5 (dm/host/hle_etr_vkn_rec_ops.c + _comp.c, dm/gfx/vkn/vkn_sync.c), x86 Linux (WSL gcc), on the
// mock Vulkan (dm/gfx/vkn/tests/vkn_mock_vk.h) with its COMMAND JOURNAL and its validator (mk_validate_on: every submitted buffer is
// replayed - commands legal inside / outside a pass, set / pipeline layout match, dynamic offsets and ranges, descriptor layouts).
// The neighbours are stubs here: the recorder of package 2.1 (etr_vkn_rec_*: a context, its command buffer, an open render pass that
// etr_vkn_rec_outside_pass ends), the entry table of hle_etr_vkn.c (etr_vkn_mode / _native / _alongside record what the package
// registers), the texture / sampler accessors of package 1.5, the shader directory (synthetic bundles written by the test).
//   pure      the NVN barrier bits of the image (0x31 0x32 0x21 0x12 0x33 0x29 0x1 0x20 0x28 0x39 0x14, the variable 0x14) -> dependencies;
//             the Vulkan 1.0 folding; the owner table covers every routed command-buffer entry and every "2.5" one has a native function;
//   native    DM_VK_NATIVE=1: barrier / dispatch / indirect / fill / copy end the open pass and record legal commands; a dispatch: pipeline,
//             set with the dynamic offsets of its UBO and SSBO, texture + image from uniform words, sampler, support, c1; the set reused
//             for the same bindings, a new one for others; an unaligned SSBO address through a shadow copy in and out; a program without a
//             bundle / a failed bundle dropped; a second context and a new recording keep their own tables; [2.6 26.11] the visibility /
//             timestamp entries are package 2.6's (etr_vkn_vis_test.c), not registered here even with DM_VK_NATIVE_OPS_VIS=1; WaitSync a full barrier; ZCull nothing; the end-of-frame
//             host barrier; sync2 through a fake vkCmdPipelineBarrier2; the GPU-written-memory self-test detects a GPU that does not write;
//   bar2      DM_VK_NATIVE_BARRIER=2: a full barrier before each dispatch; DM_VK_NATIVE_BARRIER=3: every game barrier full;
//   verify    DM_VK_NATIVE=2: alongside wrappers, today's HLE functions run, the contexts from the engine's globals, resolution counted;
//   wide      [wide ballot 26.11] DM_VK_NATIVE_WIDEBALLOT=2: a module the chain made wide gets its twin pipeline; a verified dispatch copies the
//             storage buffer, runs the twin on the copy, the real dispatch, copies out, the compare shader, a host barrier - legal for the
//             validator; three frames later equal / DIFFER counted (the result block poked); a dispatch with a storage image is not compared;
//             the first 8 dispatches and every DM_VK_NATIVE_WIDEBALLOT_EVERY-th after.
//   clu 0/1/2 [5.6 2.12] DM_VK_NATIVE_CLUSTER on a bundle with the bin's binding table (hle_etr_vkn_clu.c aliased to its key): =1 the
//             module is OUR words (a module of their size, none of the game's), its dispatches counted as ours; =0 the game's words; =2 the
//             game's module is the real one and ours its twin: a verified dispatch copies only the four outputs, joined by buffer (two
//             bindings over one range = one copy, the twin's descriptors at their places in it), the twin on the copies, the real one,
//             the joined ranges out, one compare a range - legal for the validator; equal / DIFFER by position counted three frames later.
// Build + run: dm/host/tests/etr_vkn_test.sh (this test links the package's files and the core, not hle_etr_vkn.c).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../../gfx/vkn/vkn_pool.h"
#include "../../gfx/vkn/vkn_heap.h"
#include "../../gfx/vkn/vkn_sync.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_rec_ops.h"
#include "../hle_etr_vkn_view.h"    // [С4/1 fast28]
#include "../hle_etr_vkn_fault.h"
#include "../hle_etr_vkn_clu.h"     // [5.6 2.12]

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
int xbg_shader_control_key(const void *control_0x880, char out_hex17[17]);
int etr_vkn_nvn_barrier_dep(int bits, int level, vkn_dep *d);
uint64_t etr_vkn_comp_stat(const char *n);
uint64_t etr_vkn_ops_stat(const char *n);

// ---------------------------------------------------------------- mock additions (entry points the shared mock does not have)
void vkGetPhysicalDeviceProperties2(VkPhysicalDevice p, VkPhysicalDeviceProperties2 *o) {
    vkGetPhysicalDeviceProperties(p, &o->properties);
    for (VkBaseOutStructure *s = (VkBaseOutStructure *)o->pNext; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES) ((VkPhysicalDeviceSubgroupProperties *)s)->subgroupSize = 64;
}
static int g_ind;
void vkCmdDispatchIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdDispatchIndirect", MK_E_DISPATCH); e->a[3] = MK_H(b); e->off[0] = off; e->u[7] = 1;
    if (!mk_find(MK_H(b), MK_BUFFER)) mk_err("vkCmdDispatchIndirect: dead buffer");
    g_ind++; pthread_mutex_unlock(&mk_mu);
}
static int g_b2;
static void VKAPI_CALL fake_barrier2(VkCommandBuffer cb, const VkDependencyInfo *di) {   // logged as a memory barrier of the folded masks
    g_b2++;
    const VkMemoryBarrier2 *m = di->pMemoryBarriers;
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdPipelineBarrier2", MK_E_BARRIER);
    e->u[0] = (uint32_t)m->srcStageMask; e->u[1] = (uint32_t)m->dstStageMask; e->u[2] = (uint32_t)m->srcAccessMask; e->u[3] = (uint32_t)m->dstAccessMask; e->u[7] = 2;
    pthread_mutex_unlock(&mk_mu);
}

// ---------------------------------------------------------------- [wide ballot 26.11] hle_etr_vkn_spv.cpp's doors (the package's weak symbols): off
// unless the wide child turns them on (then the listed keys come back "wide", bit 8, and their twin is the same words)
static int g_wide_t; static uint64_t g_wide_key[2];
int etr_vkn_spv_wide_mode(void) { return g_wide_t; }
size_t etr_vkn_spv_compute_key(const uint32_t *w, size_t n, uint32_t sg, uint64_t key, uint32_t *applied, uint32_t **out) {
    (void)sg; *out = NULL; if (applied) *applied = 0;
    if (!g_wide_t || (key != g_wide_key[0] && key != g_wide_key[1])) return 0;
    uint32_t *p = malloc(n * 4); if (!p) return 0; memcpy(p, w, n * 4); *out = p; if (applied) *applied = 8; return n;
}
size_t etr_vkn_spv_compute_twin(const uint32_t *w, size_t n, uint32_t sg, uint64_t key, uint32_t **out) {
    (void)sg; (void)key; *out = NULL; uint32_t *p = malloc(n * 4); if (!p) return 0; memcpy(p, w, n * 4); *out = p; return n;
}
void *etr_vkn_comp_wv_last(void);

// ---------------------------------------------------------------- the neighbours
static int g_mode_t = 1;
int etr_vkn_mode(void) { return g_mode_t; }
typedef struct { const char *name; void *fn, *wrap; void **old; } reg;
static reg g_reg[64]; static int g_nreg;
int etr_vkn_native(const char *name, void *fn) { g_reg[g_nreg++] = (reg){name, fn, NULL, NULL}; return 0; }
int etr_vkn_alongside(const char *name, void *fn, void **old) { g_reg[g_nreg++] = (reg){name, NULL, fn, old}; return 0; }
static reg *find(const char *name) { for (int i = 0; i < g_nreg; i++) if (!strcmp(g_reg[i].name, name)) return &g_reg[i]; return NULL; }
static char g_dir[256];
const char *dm_vk_shader_directory(void) { return g_dir; }
// recorder (package 2.1's interface)
struct etr_vkn_rec { VkCommandBuffer cb; int ctx, in_pass, outs; uint64_t serial; };   // [С4/1] serial: etr_vkn_rec_serial
static struct etr_vkn_rec g_rec[2]; static uint8_t g_nvncb[2][64];
static VkRenderPass g_rp; static VkFramebuffer g_fb; static VkCommandPool g_cpool;
etr_vkn_rec *etr_vkn_rec_cur(void *c) { for (int i = 0; i < 2; i++) if (c == g_nvncb[i]) return g_rec[i].cb ? &g_rec[i] : NULL; return NULL; }
VkCommandBuffer etr_vkn_rec_cb(etr_vkn_rec *r) { return r->cb; }
void etr_vkn_rec_outside_pass(etr_vkn_rec *r) { if (r->in_pass) { vkCmdEndRenderPass(r->cb); r->in_pass = 0; } r->outs++; }
int etr_vkn_rec_inside_pass(etr_vkn_rec *r) { (void)r; return -1; }
int etr_vkn_rec_ctx_index(etr_vkn_rec *r) { return r->ctx; }
uint64_t etr_vkn_rec_serial(etr_vkn_rec *r) { return r->serial; }   // [С4/1 26.11] (0 = unknown: the command buffer alone, as before)
static void begin_pass(etr_vkn_rec *r) {
    const VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = g_rp, .framebuffer = g_fb, .renderArea = {{0, 0}, {64, 64}}};
    vkCmdBeginRenderPass(r->cb, &bi, VK_SUBPASS_CONTENTS_INLINE); r->in_pass = 1;
}
static VkCommandBuffer new_cb(void) {
    const vkn_dev *d = vkn_device();
    VkCommandBuffer cb; const VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_cpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    vkAllocateCommandBuffers(d->dev, &ai, &cb);
    const VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cb, &bi);
    return cb;
}
static void submit(VkCommandBuffer cb) {
    vkEndCommandBuffer(cb);
    const VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    vkn_queue_lock(); vkQueueSubmit(vkn_device()->queue, 1, &si, VK_NULL_HANDLE); vkn_queue_unlock();
}
// package 1.5's accessors: texture id 3 sampled, id 4 storage, sampler id 2
static VkImage g_img[2]; static VkImageView g_view[2]; static VkSampler g_smp; static vkn_heap *g_th, *g_sh;
static vkn_img *g_img4;   // [3.13] the wide child: id 4 as a vkn_img of ours (the verify's scratch twin copies it)
int etr_vkn_tex_id_view(uint32_t id, VkImageView *v, VkImageUsageFlags *u, uint64_t *gen, vkn_img **img) {
    *img = NULL;   // (no vkn_img: the test's images are plain mock images in their layouts already)
    if (id == 3) { *v = g_view[0]; *u = VK_IMAGE_USAGE_SAMPLED_BIT; *gen = 7; return 1; }
    if (id == 4) { *v = g_view[1]; *u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT; *gen = 8; *img = g_img4; return 1; }
    return 0;
}
VkSampler etr_vkn_samp_id(uint32_t id) { return id == 2 ? g_smp : VK_NULL_HANDLE; }
// [С4/1 fast28] hle_etr_vkn_tex.c's accessor with the registered description: id 5 = a 3D B10G11R11 volume (the froxels of fast28) under a
// 2D registered view; the other ids as above (no description: the heap view). vkn_rpass's resting-layout door (not linked here): no-ops.
static vkn_img *g_vol; static VkImageView g_vol_v; static vkn_view_desc g_vol_reg;
int etr_vkn_tex_id_view_desc(uint32_t id, VkImageView *v, VkImageUsageFlags *u, uint64_t *gen, vkn_img **img, vkn_view_desc *reg) {
    if (id == 5 && g_vol) { *v = g_vol_v; *u = g_vol->d.usage; *gen = 9; *img = g_vol; *reg = g_vol_reg; return 2; }
    return etr_vkn_tex_id_view(id, v, u, gen, img);
}
int vkn_rp_use(vkn_img *im) { (void)im; return 0; }
VkImageLayout vkn_rp_rest(const vkn_img *im) { (void)im; return VK_IMAGE_LAYOUT_GENERAL; }
void *etr_vkn_tex_heap_any(void) { return g_th; }
void *etr_vkn_samp_heap_any(void) { return g_sh; }
static void make_images(void) {
    const vkn_dev *d = vkn_device();
    for (int i = 0; i < 2; i++) {
        const VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {16, 16, 1}, .mipLevels = 1, .arrayLayers = 1,
                                      .samples = VK_SAMPLE_COUNT_1_BIT, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | (i ? VK_IMAGE_USAGE_STORAGE_BIT : 0)};
        vkCreateImage(d->dev, &ci, NULL, &g_img[i]);
        VkDeviceMemory m; uint64_t bytes; CHECK_EQ(vkn_image_mem(g_img[i], &m, &bytes), 0);
        const VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_img[i], .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                          .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCreateImageView(d->dev, &vi, NULL, &g_view[i]);
    }
    const VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    vkCreateSampler(d->dev, &si, NULL, &g_smp);
    const VkSubpassDescription sp = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS};
    const VkRenderPassCreateInfo rc = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .subpassCount = 1, .pSubpasses = &sp};
    vkCreateRenderPass(d->dev, &rc, NULL, &g_rp);
    const VkFramebufferCreateInfo fc = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = g_rp, .width = 64, .height = 64, .layers = 1};
    vkCreateFramebuffer(d->dev, &fc, NULL, &g_fb);
    const VkCommandPoolCreateInfo pc = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = d->family};
    vkCreateCommandPool(d->dev, &pc, NULL, &g_cpool);
}
static void images_to_layouts(VkCommandBuffer cb) {   // what the texture path does before the images are read: sampled read-only, storage GENERAL
    for (int i = 0; i < 2; i++) {
        const VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = i ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = g_img[i], .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    }
}

// ---------------------------------------------------------------- bundles
typedef struct { uint32_t binding, type, count, bytes, source, slot, sampler_slot, flags; } xb;
static uint64_t write_bundle(const uint8_t *control, uint32_t stage, const xb *b, uint32_t nb, uint32_t c1, const uint32_t *spv, uint32_t nw) {
    char key[17]; xbg_shader_control_key(control, key);
    char path[400]; snprintf(path, sizeof path, "%s/%s.xgs", g_dir, key);
    FILE *f = fopen(path, "wb");
    const uint32_t h[8] = {0x31534758, 1, stage, nb, 0, c1, nw * 4, 0};
    fwrite(h, 4, 8, f); fwrite(b, 32, nb, f);
    for (uint32_t i = 0; i < c1; i++) { const uint8_t v = (uint8_t)i; fwrite(&v, 1, 1, f); }
    fwrite(spv, 4, nw, f); fclose(f);
    return strtoull(key, NULL, 16);
}
static uint32_t g_spv[128]; static uint32_t g_nspv;   // [С4/1 fast28] 128: bundle 6 carries image types
static void spv_with(const uint32_t (*dec)[2], int n) {   // header + OpDecorate %id Binding / DescriptorSet 0 for each (id, binding)
    g_nspv = 0; const uint32_t hdr[5] = {0x07230203u, 0x10000, 0, 200, 0}; memcpy(g_spv, hdr, sizeof hdr); g_nspv = 5;
    for (int i = 0; i < n; i++) {
        const uint32_t a[4] = {4u << 16 | 71, dec[i][0], 33, dec[i][1]}, s[4] = {4u << 16 | 71, dec[i][0], 34, 0};
        memcpy(g_spv + g_nspv, a, 16); g_nspv += 4; memcpy(g_spv + g_nspv, s, 16); g_nspv += 4;
    }
}
static uint8_t g_ctrl[7][0x880];
static uint8_t g_prog[7][112] __attribute__((aligned(16)));
typedef uint8_t (*fn_pset)(void *, int, const NVNshaderData *);
static int g_hle_pset;
static uint8_t hle_pset(void *p, int n, const NVNshaderData *sd) { (void)p; (void)n; (void)sd; g_hle_pset++; return 1; }
static void set_shaders(int i, int n) {
    reg *r = find("nvnProgramSetShaders"); CHECK(r && r->wrap);
    if (!r || !r->wrap) return;
    *r->old = (void *)hle_pset;
    NVNshaderData sd[2]; memset(sd, 0, sizeof sd); sd[0].control = g_ctrl[i]; sd[1].control = g_ctrl[(i + 1) % 7];
    CHECK(((fn_pset)r->wrap)(g_prog[i], n, sd) == 1);
}
// bundle 0: the compute program of the dispatch test; 1: with the two bindless pool arrays; 2: a vertex shader alone; 3: an unsupported source;
// 4: no bundle at all; 5: a driver-0 block
static void bundles(void) {
    for (int i = 0; i < 7; i++) memset(g_ctrl[i], 0x30 + i, sizeof g_ctrl[i]);
    const xb b0[] = {
        {5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 1392, 1, ~0u, ~0u, 0},                          // support
        {11, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, 0, 11, 3u << 16 | 4, ~0u, 0},                  // SSBO: words 4 / 5 of slot 0, size word 6
        {12, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, 9, 3u << 16 | 8, 3u << 16 | 9, 2u << 20 | 0x80000100u},   // texture word 8 | sampler word 9 << 20
        {13, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, 0, 10, 3u << 16 | 10, ~0u, 0x80000101u},          // image word 10
        {14, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, 9, 3u << 16 | 12, 3u << 16 | 13, 2u << 20},   // texture id 9: none -> placeholder
        {23, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 2, 0, ~0u, 0},                           // uniform slot 0
        {71, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 4, 0, ~0u, 0},                           // c1
    };
    spv_with((const uint32_t[][2]){{40, 5}, {41, 11}}, 2);
    write_bundle(g_ctrl[0], 5, b0, 7, 256, g_spv, g_nspv);
    const xb b1[] = {{5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 1392, 1, ~0u, ~0u, 0}, {95, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64, 0, 12, 0, ~0u, 0x80000100u},
                     {101, VK_DESCRIPTOR_TYPE_SAMPLER, 64, 0, 13, 0, ~0u, 0}};
    spv_with((const uint32_t[][2]){{40, 5}, {50, 95}, {51, 101}}, 3);
    write_bundle(g_ctrl[1], 5, b1, 3, 0, g_spv, g_nspv);
    spv_with(NULL, 0);
    write_bundle(g_ctrl[2], 0, b1, 1, 0, g_spv, g_nspv);
    const xb b3[] = {{3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, 0, 3, 0, ~0u, 0}};
    write_bundle(g_ctrl[3], 5, b3, 1, 0, g_spv, g_nspv);
    const xb b5[] = {{143, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 5, 0, ~0u, 0}};
    write_bundle(g_ctrl[5], 5, b5, 1, 0, g_spv, g_nspv);
    // [С4/1 fast28] bundle 6: 4b251970f0dd0f51's shape - storage images of a 3D volume, R32ui declared (47) and formatless (35); an SSBO
    const xb b6[] = {{11, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, 0, 11, 3u << 16 | 24, ~0u, 0}, {35, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, 0, 10, 3u << 16 | 15, ~0u, 0x80000201u},
                     {47, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, 0, 10, 3u << 16 | 14, ~0u, 0x80010200u}};
    spv_with((const uint32_t[][2]){{60, 47}, {65, 35}, {41, 11}}, 3);
    const uint32_t ty[] = {4u << 16 | 21, 61, 32, 0,  9u << 16 | 25, 62, 61, 2, 0, 0, 0, 2, 33,  9u << 16 | 25, 66, 61, 2, 0, 0, 0, 2, 0,
                           4u << 16 | 32, 63, 0, 62,  4u << 16 | 32, 67, 0, 66,  4u << 16 | 59, 63, 60, 0,  4u << 16 | 59, 67, 65, 0};
    memcpy(g_spv + g_nspv, ty, sizeof ty); g_nspv += sizeof ty / 4;
    write_bundle(g_ctrl[6], 5, b6, 3, 0, g_spv, g_nspv);
}

// ---------------------------------------------------------------- the game's calls (through what the package registered)
#define NAT(name, T) ((T)find(name)->fn)
typedef void (*f_bar)(void *, int); typedef void (*f_prog)(void *, const void *, int); typedef void (*f_ubos)(void *, int, int, int, const NVNbufferRange *);
typedef void (*f_disp)(void *, int, int, int); typedef void (*f_ind)(void *, uint64_t); typedef void (*f_clr)(void *, uint64_t, size_t, uint32_t);
typedef void (*f_copy)(void *, uint64_t, uint64_t, size_t, int); typedef void (*f_rep)(void *, int, uint64_t); typedef void (*f_val)(void *, uint32_t, uint64_t);
typedef void (*f_wev)(void *, const void *, int, uint32_t); typedef void (*f_ws)(void *, const void *); typedef void (*f_z)(void *, uint64_t, size_t);
typedef void (*f_en)(void *, uint32_t); typedef void (*f_cond)(void *, int, uint64_t); typedef void (*f_reset)(void *, int); typedef void (*f_ubo)(void *, int, int, uint64_t, size_t);
static uint64_t g_since;
static int count_ops(VkCommandBuffer cb, int op) { int n = 0; for (uint64_t s = g_since; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->cb == cb && e->op == op) n++; } return n; }
static const mk_ev *last_op(VkCommandBuffer cb, int op) { const mk_ev *l = NULL; for (uint64_t s = g_since; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->cb == cb && e->op == op) l = e; } return l; }

// ================================================================================================================ pure
static void test_pure(void) {
    vkn_sync_init(NULL, 1, 0);
    const uint64_t SH = VKN_S2_VERTEX_SHADER | VKN_S2_GEOMETRY | VKN_S2_FRAGMENT_SHADER | VKN_S2_COMPUTE, FS = VKN_S2_FRAGMENT_SHADER | VKN_S2_EARLY_TESTS | VKN_S2_LATE_TESTS | VKN_S2_COLOR_OUTPUT;
    vkn_dep d;
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0, 1, &d), 0); CHECK_EQ(etr_vkn_nvn_barrier_dep(0x40, 1, &d), 0); CHECK_EQ(etr_vkn_nvn_barrier_dep(0x80, 3, &d), 0);
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x2, 1, &d), 0); CHECK_EQ(etr_vkn_nvn_barrier_dep(0x4, 1, &d), 0);   // fragment order alone
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x31, 1, &d), 1);   // 78 sites: compute / graphics -> everything
    CHECK(d.src_stage == VKN_S2_ALL_COMMANDS && d.src_access == VKN_A2_MEMORY_WRITE && (d.dst_stage & VKN_S2_ALL_COMMANDS) && (d.dst_stage & SH) == SH);
    CHECK((d.dst_access & (VKN_A2_MEMORY_READ | VKN_A2_SHADER_READ | VKN_A2_UNIFORM_READ | VKN_A2_INPUT_ATT_READ)) == (VKN_A2_MEMORY_READ | VKN_A2_SHADER_READ | VKN_A2_UNIFORM_READ | VKN_A2_INPUT_ATT_READ));
    CHECK(!(d.dst_stage & (VKN_S2_TESS_CONTROL | VKN_S2_TESS_EVAL)));   // the device has no tessellation
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x32, 1, &d), 1);   // 34: render target -> sampled: fragment writes are the source
    CHECK(d.src_stage == FS && d.src_access == (VKN_A2_COLOR_WRITE | VKN_A2_DS_WRITE | VKN_A2_SHADER_WRITE) && (d.dst_stage & FS) == FS && (d.dst_stage & VKN_S2_COMPUTE));
    CHECK((d.dst_access & VKN_A2_COLOR_WRITE) && (d.dst_access & VKN_A2_SHADER_READ));
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x12, 1, &d), 1); CHECK(d.src_stage == FS && (d.dst_access & VKN_A2_SHADER_READ) && !(d.dst_access & VKN_A2_UNIFORM_READ));
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x14, 1, &d), 1); CHECK(d.src_stage == FS);
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x21, 1, &d), 1); CHECK(d.src_stage == VKN_S2_ALL_COMMANDS && (d.dst_access & VKN_A2_SHADER_WRITE) && !(d.dst_access & VKN_A2_INPUT_ATT_READ));
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x29, 1, &d), 1); CHECK((d.dst_stage & VKN_S2_DRAW_INDIRECT) && (d.dst_access & VKN_A2_INDIRECT_READ));
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x28, 1, &d), 1); CHECK(d.src_stage == VKN_S2_ALL_COMMANDS && (d.dst_stage & VKN_S2_DRAW_INDIRECT) && !(d.dst_stage & VKN_S2_ALL_COMMANDS));
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x20, 1, &d), 1); CHECK(d.src_stage == VKN_S2_ALL_COMMANDS && (d.dst_stage & SH) == SH && !(d.dst_stage & VKN_S2_DRAW_INDIRECT));
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x1, 1, &d), 1); CHECK(d.dst_stage == VKN_S2_ALL_COMMANDS && d.dst_access == (VKN_A2_MEMORY_READ | VKN_A2_MEMORY_WRITE));
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x33, 1, &d), 1); CHECK(d.src_stage == VKN_S2_ALL_COMMANDS);
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x39, 1, &d), 1); CHECK((d.dst_stage & VKN_S2_DRAW_INDIRECT));
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x12, 3, &d), 1); CHECK(d.src_stage == VKN_S2_ALL_COMMANDS && d.dst_stage == VKN_S2_ALL_COMMANDS);   // level 3: full
    CHECK_EQ(etr_vkn_nvn_barrier_dep(0x2, 3, &d), 1);
    // the Vulkan 1.0 fold
    VkPipelineStageFlags s, t; VkAccessFlags sa, da;
    vkn_dep x = {VKN_S2_COPY | VKN_S2_CLEAR, VKN_S2_INDEX_INPUT | VKN_S2_PRE_RASTER, VKN_A2_STORAGE_WRITE, VKN_A2_SAMPLED_READ | VKN_A2_STORAGE_READ, 0};
    vkn_sync_fold(&x, &s, &t, &sa, &da);
    CHECK_EQ(s, VK_PIPELINE_STAGE_TRANSFER_BIT); CHECK_EQ(t, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT);
    CHECK_EQ(sa, VK_ACCESS_SHADER_WRITE_BIT); CHECK_EQ(da, VK_ACCESS_SHADER_READ_BIT);
    x = (vkn_dep){0, 0, VKN_A2_MEMORY_WRITE, VKN_A2_MEMORY_READ, 0};
    vkn_sync_fold(&x, &s, &t, &sa, &da);
    CHECK(s == VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT && t == VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT && !sa && !da);
    x = vkn_dep_host(); vkn_sync_fold(&x, &s, &t, &sa, &da);
    CHECK(s == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT && t == VK_PIPELINE_STAGE_HOST_BIT && da == VK_ACCESS_HOST_READ_BIT);
    // the owner table: every routed command-buffer entry (hle_etr_vkn_sites.h) has an owner; 2.5's ones a native function
    static const char *const ent[] = {
#define ETR_VKN_CMD_ENTRY(n) #n,
#include "../hle_etr_vkn_sites.h"
#undef ETR_VKN_CMD_ENTRY
    };
    int mine = 0;
    for (unsigned i = 0; i < sizeof ent / sizeof *ent; i++) {
        const char *why = NULL; const char *o = etr_vkn_ops_owner(ent[i], &why);
        if (!o) { fprintf(stdout, "FAIL: entry %s has no owner\n", ent[i]); g_fails++; }
        g_checks++;
        if (o && !strcmp(o, "2.5")) { mine++; CHECK(etr_vkn_ops_native_fn(ent[i]) != NULL); }
        else if (o) CHECK(why && *why);
    }
    CHECK_EQ(sizeof ent / sizeof *ent, 58);
    CHECK_EQ(mine, 13);
    CHECK(etr_vkn_ops_owner("nvnCommandBufferDrawArrays", NULL) == NULL);
}

// ================================================================================================================ native (mode 1)
static uint8_t *g_mem; static vkn_pool *g_pool;   // "pool memory": the game's NVN addresses are its CPU addresses
#define A(o) ((uint64_t)(uintptr_t)(g_mem + (o)))
static void setup_device(int heaps) {
    const vkn_pool_cfg pc = {.family = 0, .cached = -1, .selftest = 0, .addr_bits = 0, .max_allocs = 0};
    CHECK_EQ(vkn_pool_init(&pc), 0);
    const vkn_heap_cfg hc = {.mem_cap = 64ull << 20, .chunk_mb = 4, .uab = 0, .max_samplers = 64, .placeholder_clear = 1};
    CHECK_EQ(vkn_heap_init(&hc), 0);
    const char *why = NULL;
    g_pool = vkn_pool_create(1 << 20, 4096, VKN_PU_STREAM, 1, &why); CHECK(g_pool != NULL); g_mem = g_pool->cpu;
    make_images();
    if (heaps) { g_th = vkn_heap_create(VKN_HEAP_TEX, 100, 100, &why); g_sh = vkn_heap_create(VKN_HEAP_SAMP, 100, 100, &why); CHECK(g_th && g_sh); }
}
static void ubo_words(uint32_t off, uint64_t ssbo, uint32_t ssbo_size) {   // slot 0's block: SSBO address / size, texture 3 | sampler 2, image 4
    uint32_t *w = (uint32_t *)(g_mem + off);
    w[4] = (uint32_t)ssbo; w[5] = (uint32_t)(ssbo >> 32); w[6] = ssbo_size; w[8] = 3; w[9] = 2; w[10] = 4; w[12] = 9; w[13] = 2;
}
static void test_native(void) {
    snprintf(g_dir, sizeof g_dir, "/tmp/etr_vkn_ops_test_%d", (int)getpid()); mkdir(g_dir, 0755);
    setenv("DM_VK_NATIVE_OPS_VIS", "1", 1);
    g_mode_t = 1; setup_device(1); bundles();
    mk_validate_on = 1;
    etr_vkn_ops_install(NULL, 0);
    CHECK_EQ(etr_vkn_ops_barrier_level(), 1);
    int nat = 0; for (int i = 0; i < g_nreg; i++) nat += g_reg[i].fn != NULL;
    CHECK_EQ(nat, 13); CHECK(!find("nvnCommandBufferReportCounter"));   // [2.6 26.11] the visibility / timestamp entries: package 2.6 (DM_VK_NATIVE_OPS_VIS=1 is read there) CHECK(find("nvnProgramSetShaders") && find("nvnProgramSetShaders")->wrap);
    // programs: SetShaders queues the bundles; the worker builds the compute ones
    for (int i = 0; i < 7; i++) set_shaders(i, 1);
    uint8_t gfx[112]; { reg *r = find("nvnProgramSetShaders"); NVNshaderData sd[2]; memset(sd, 0, sizeof sd); sd[0].control = g_ctrl[0]; sd[1].control = g_ctrl[1]; ((fn_pset)r->wrap)(gfx, 2, sd); }
    CHECK_EQ(g_hle_pset, 8);
    etr_vkn_comp_drain();
    CHECK_EQ(etr_vkn_comp_stat("ready"), 4);         // 0, 1 (pools moved), 5 (driver0), [С4/1 fast28] 6 (storage volume)
    CHECK_EQ(etr_vkn_comp_stat("notcs"), 1);         // the vertex shader alone
    CHECK_EQ(etr_vkn_comp_stat("bad_source"), 1);    // source 3
    CHECK_EQ(etr_vkn_comp_stat("bad_missing"), 1);   // bundle 4 is not on disk
    CHECK_EQ(etr_vkn_comp_stat("moved"), 2);
    CHECK(etr_vkn_comp_of(g_prog[0]) && etr_vkn_comp_of(g_prog[2]) && !etr_vkn_comp_of(gfx));
    // context 2 records, a render pass open
    g_rec[0] = (struct etr_vkn_rec){new_cb(), 2, 0, 0, 0}; g_rec[1] = (struct etr_vkn_rec){new_cb(), 8, 0, 0, 0};
    VkCommandBuffer cb = g_rec[0].cb; void *c = g_nvncb[0];
    g_since = mk_seq;
    images_to_layouts(cb);
    begin_pass(&g_rec[0]);
    ubo_words(0x1000, A(0x8000), 0x100);
    NAT("nvnCommandBufferBindProgram", f_prog)(c, g_prog[0], NVN_SHADER_STAGE_COMPUTE_BIT);
    NAT("nvnCommandBufferBindProgram", f_prog)(c, gfx, 0x1f);
    const NVNbufferRange ub = {A(0x1000), 0x400};
    NAT("nvnCommandBufferBindUniformBuffers", f_ubos)(c, 5, 0, 1, &ub);
    const etr_vkn_ops_ctx *st = etr_vkn_ops_state(2);
    CHECK(st && st->cs_prog == g_prog[0] && st->gfx_prog == gfx && st->gfx_stages == 0x1f && st->ub[5][0].addr == A(0x1000) && st->cb == cb);
    NAT("nvnCommandBufferBarrier", f_bar)(c, 0x31);
    CHECK(!g_rec[0].in_pass && g_rec[0].outs == 1);
    CHECK_EQ(count_ops(cb, MK_E_END_RP), 1);
    const mk_ev *b = last_op(cb, MK_E_BARRIER); CHECK(b && !b->a[0] && b->u[0] == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT && b->u[2] == VK_ACCESS_MEMORY_WRITE_BIT && (b->u[3] & VK_ACCESS_SHADER_READ_BIT));
    NAT("nvnCommandBufferBarrier", f_bar)(c, 0x2);    // fragment order alone: nothing
    CHECK_EQ(etr_vkn_ops_stat("bar_frag"), 1);
    // the dispatch
    begin_pass(&g_rec[0]);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 4, 2, 1);
    CHECK(!g_rec[0].in_pass);
    CHECK_EQ(count_ops(cb, MK_E_DISPATCH), 1); CHECK_EQ(count_ops(cb, MK_E_BIND_PIPE), 1); CHECK_EQ(count_ops(cb, MK_E_BIND_SETS), 1);
    const mk_ev *bs = last_op(cb, MK_E_BIND_SETS);
    CHECK(bs && bs->u[0] == VK_PIPELINE_BIND_POINT_COMPUTE && bs->n == 2);   // SSBO (binding 11) then UBO (binding 23): binding order
    CHECK(bs && bs->dyn[0] == (uint32_t)(g_pool->buf_off + 0x8000) && bs->dyn[1] == (uint32_t)(g_pool->buf_off + 0x1000));
    const mk_dw *dw = bs ? mk_set_dw((VkDescriptorSet)(uintptr_t)bs->a[1], 12, 0) : NULL;
    CHECK(dw && dw->view == g_view[0] && dw->smp == g_smp && dw->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    dw = bs ? mk_set_dw((VkDescriptorSet)(uintptr_t)bs->a[1], 13, 0) : NULL; CHECK(dw && dw->view == g_view[1] && dw->layout == VK_IMAGE_LAYOUT_GENERAL);
    dw = bs ? mk_set_dw((VkDescriptorSet)(uintptr_t)bs->a[1], 14, 0) : NULL; CHECK(dw && dw->view != g_view[0] && dw->layout == VK_IMAGE_LAYOUT_GENERAL);   // placeholder
    dw = bs ? mk_set_dw((VkDescriptorSet)(uintptr_t)bs->a[1], 11, 0) : NULL; CHECK(dw && dw->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC && dw->buf == g_pool->buf && dw->range == (1u << 20) - 0x8000);   // [fast40] SSBO_WIDEN=1: full pool rest > 256 KB, ignores word+2
    dw = bs ? mk_set_dw((VkDescriptorSet)(uintptr_t)bs->a[1], 23, 0) : NULL; CHECK(dw && dw->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC && dw->range == 0x400);
    dw = bs ? mk_set_dw((VkDescriptorSet)(uintptr_t)bs->a[1], 71, 0) : NULL; CHECK(dw && dw->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && dw->range == 256);
    dw = bs ? mk_set_dw((VkDescriptorSet)(uintptr_t)bs->a[1], 5, 0) : NULL; CHECK(dw && dw->range == 1392);
    CHECK_EQ(etr_vkn_comp_stat("ssbo_rest"), 1); CHECK_EQ(etr_vkn_comp_stat("ssbo_size"), 0); CHECK_EQ(etr_vkn_comp_stat("ph_tex"), 1); CHECK_EQ(etr_vkn_comp_stat("set_new"), 1);
    // again: the same set, nothing rebound
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);
    CHECK_EQ(count_ops(cb, MK_E_DISPATCH), 2); CHECK_EQ(count_ops(cb, MK_E_BIND_PIPE), 1); CHECK_EQ(count_ops(cb, MK_E_BIND_SETS), 1); CHECK_EQ(etr_vkn_comp_stat("set_hit"), 1);
    // another SSBO address (aligned): widened range = pool rest from 0x9000
    ubo_words(0x1000, A(0x9000), 0x100);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);
    CHECK_EQ(count_ops(cb, MK_E_BIND_SETS), 2); CHECK_EQ(etr_vkn_comp_stat("set_new"), 2);
    // unaligned: keeps word+2 / cap (never tries to ring-copy the whole pool), shadow copy in + out
    ubo_words(0x1000, A(0x9004), 0x100);
    const int copies0 = count_ops(cb, MK_E_COPY_BUF);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);
    CHECK_EQ(count_ops(cb, MK_E_COPY_BUF) - copies0, 2); CHECK_EQ(etr_vkn_comp_stat("shadow"), 1); CHECK_EQ(etr_vkn_comp_stat("ssbo_size"), 1);
    const mk_ev *cp = last_op(cb, MK_E_COPY_BUF); CHECK(cp && cp->a[1] == MK_H(g_pool->buf) && cp->off[1] == g_pool->buf_off + 0x9004 && cp->off[2] == 0x100);
    // the size word not plausible: the rest of the pool (widened, no 256 KB cap)
    ubo_words(0x1000, A(0x9000), 0xffffffffu);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1); CHECK_EQ(etr_vkn_comp_stat("ssbo_rest"), 4);
    // indirect
    NAT("nvnCommandBufferDispatchComputeIndirect", f_ind)(c, A(0x2000));
    CHECK_EQ(g_ind, 1); const mk_ev *di = last_op(cb, MK_E_DISPATCH); CHECK(di && di->u[7] == 1 && di->a[3] == MK_H(g_pool->buf) && di->off[0] == g_pool->buf_off + 0x2000);
    NAT("nvnCommandBufferDispatchComputeIndirect", f_ind)(c, 0x1234);   // in no pool: dropped
    CHECK_EQ(etr_vkn_ops_stat("DispatchComputeIndirect.fails"), 1);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 0, 1, 1); CHECK_EQ(etr_vkn_ops_stat("disp_zero"), 1);
    // programs that cannot dispatch
    const int d0 = count_ops(cb, MK_E_DISPATCH);
    NAT("nvnCommandBufferBindProgram", f_prog)(c, g_prog[3], NVN_SHADER_STAGE_COMPUTE_BIT); NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);
    NAT("nvnCommandBufferBindProgram", f_prog)(c, g_prog[4], NVN_SHADER_STAGE_COMPUTE_BIT); NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);
    uint8_t unknown[112]; NAT("nvnCommandBufferBindProgram", f_prog)(c, unknown, NVN_SHADER_STAGE_COMPUTE_BIT); NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);
    CHECK_EQ(count_ops(cb, MK_E_DISPATCH), d0); CHECK_EQ(etr_vkn_comp_stat("fail_failed"), 2); CHECK_EQ(etr_vkn_comp_stat("fail_noprog"), 1);
    CHECK_EQ(etr_vkn_ops_stat("DispatchCompute.fails"), 3);
    // the driver-0 block (a fresh 4 KB block per dispatch, with the SSBO / UBO tables)
    NAT("nvnCommandBufferBindProgram", f_prog)(c, g_prog[5], NVN_SHADER_STAGE_COMPUTE_BIT); NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 2, 1, 1);
    CHECK_EQ(count_ops(cb, MK_E_DISPATCH), d0 + 1); CHECK_EQ(etr_vkn_comp_stat("drv0"), 1);
    // fill / copy outside the pass
    begin_pass(&g_rec[0]);
    NAT("nvnCommandBufferClearBuffer", f_clr)(c, A(0x3000), 8, 0xffffffffu);
    CHECK(!g_rec[0].in_pass); const mk_ev *fb = last_op(cb, MK_E_FILL_BUF); CHECK(fb && fb->off[0] == g_pool->buf_off + 0x3000 && fb->off[1] == 8 && fb->u[0] == 0xffffffffu);
    NAT("nvnCommandBufferClearBuffer", f_clr)(c, A(0x3000), 6, 0); CHECK_EQ(etr_vkn_ops_stat("ClearBuffer.fails"), 1);
    begin_pass(&g_rec[0]);
    NAT("nvnCommandBufferCopyBufferToBuffer", f_copy)(c, A(0x3000), A(0x5000), 0x40, 0);
    CHECK(!g_rec[0].in_pass); cp = last_op(cb, MK_E_COPY_BUF); CHECK(cp && cp->off[0] == g_pool->buf_off + 0x3000 && cp->off[1] == g_pool->buf_off + 0x5000 && cp->off[2] == 0x40);
    // [2.6 26.11] reports / conditions: package 2.6 (etr_vkn_vis_test.c); ZCull: nothing recorded
    const int ev0 = (int)(mk_seq - g_since);
    NAT("nvnCommandBufferSaveZCullData", f_z)(c, A(0x6000), 64); NAT("nvnCommandBufferRestoreZCullData", f_z)(c, A(0x6000), 64);
    CHECK_EQ((int)(mk_seq - g_since), ev0);
    // WaitSync: a full barrier outside the pass
    begin_pass(&g_rec[0]);
    NAT("nvnCommandBufferWaitSync", f_ws)(c, NULL);
    b = last_op(cb, MK_E_BARRIER); CHECK(!g_rec[0].in_pass && b && b->u[0] == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT && b->u[1] == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    // the other context keeps its own table: no UBO there -> the zero block
    VkCommandBuffer cb2 = g_rec[1].cb; void *c2 = g_nvncb[1];
    images_to_layouts(cb2);
    NAT("nvnCommandBufferBindProgram", f_prog)(c2, g_prog[0], NVN_SHADER_STAGE_COMPUTE_BIT);
    const uint64_t z0 = etr_vkn_comp_stat("zero_ubo");
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c2, 1, 1, 1);
    CHECK_EQ(count_ops(cb2, MK_E_DISPATCH), 1); CHECK_EQ(etr_vkn_comp_stat("zero_ubo"), z0 + 1); CHECK_EQ(etr_vkn_comp_stat("ssbo_none"), 1);
    CHECK(etr_vkn_ops_state(2)->ub[5][0].addr == A(0x1000) && etr_vkn_ops_state(8)->ub[5][0].addr == 0);
    {   // [С4/1 fast28] DM_VK_NATIVE_ZEROSINK: the SSBO without an address is NOT the zero block the zero UBO (binding 23) reads
        const mk_ev *zb = last_op(cb2, MK_E_BIND_SETS);
        const mk_dw *s11 = zb ? mk_set_dw((VkDescriptorSet)(uintptr_t)zb->a[1], 11, 0) : NULL, *u23 = zb ? mk_set_dw((VkDescriptorSet)(uintptr_t)zb->a[1], 23, 0) : NULL;
        const uint64_t o11 = s11 ? s11->off + (zb->n > 0 ? zb->dyn[0] : 0) : 0, o23 = u23 ? u23->off + (zb->n > 1 ? zb->dyn[1] : 0) : 0;
        CHECK(s11 && u23 && (s11->buf != u23->buf || o11 != o23)); CHECK_EQ(etr_vkn_fault_stat("sink_comp"), 1);
    }
    {   // [С4/1 fast28] storage images of a 3D volume (B10G11R11, registered with a 2D view): R32ui declared -> an R32_UINT 3D view; formatless -> its own format, 3D
        vkn_img_desc vd; memset(&vd, 0, sizeof vd); vd.type = VK_IMAGE_TYPE_3D; vd.format = VK_FORMAT_B10G11R11_UFLOAT_PACK32; vd.w = 16; vd.h = 8; vd.d = 4; vd.layers = 1; vd.levels = 1;
        vd.samples = VK_SAMPLE_COUNT_1_BIT; vd.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; vd.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        g_vol = vkn_img_create(&vd, 77, NULL); CHECK(g_vol && vkn_img_bind(g_vol));
        memset(&g_vol_reg, 0, sizeof g_vol_reg); g_vol_reg.type = VK_IMAGE_VIEW_TYPE_3D; g_vol_reg.format = vd.format; g_vol_reg.levels = 1; g_vol_reg.layers = 1; g_vol_reg.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        g_vol_v = vkn_img_view(g_vol, &g_vol_reg); CHECK(g_vol_v != VK_NULL_HANDLE);
        g_vol_reg.type = VK_IMAGE_VIEW_TYPE_2D;   // (what the engine registered: another target)
        { const VkImageMemoryBarrier vb = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = g_vol->img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
          vkCmdPipelineBarrier(cb2, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &vb); }
        uint32_t *w = (uint32_t *)(g_mem + 0x1800); memset(w, 0, 0x100); w[14] = 5; w[15] = 5;
        const NVNbufferRange ub2 = {A(0x1800), 0x100};
        NAT("nvnCommandBufferBindUniformBuffers", f_ubos)(c2, 5, 0, 1, &ub2);
        NAT("nvnCommandBufferBindProgram", f_prog)(c2, g_prog[6], NVN_SHADER_STAGE_COMPUTE_BIT);
        NAT("nvnCommandBufferDispatchCompute", f_disp)(c2, 2, 2, 1);
        CHECK_EQ(count_ops(cb2, MK_E_DISPATCH), 2);
        const mk_ev *vb6 = last_op(cb2, MK_E_BIND_SETS);
        const mk_dw *d47 = vb6 ? mk_set_dw((VkDescriptorSet)(uintptr_t)vb6->a[1], 47, 0) : NULL, *d35 = vb6 ? mk_set_dw((VkDescriptorSet)(uintptr_t)vb6->a[1], 35, 0) : NULL;
        const mk_obj *v47 = d47 ? mk_obj_of(MK_H(d47->view)) : NULL, *v35 = d35 ? mk_obj_of(MK_H(d35->view)) : NULL;
        CHECK(v47 && v47->vci.format == VK_FORMAT_R32_UINT && v47->vci.viewType == VK_IMAGE_VIEW_TYPE_3D && v47->vci.image == g_vol->img && d47->layout == VK_IMAGE_LAYOUT_GENERAL);
        CHECK(v35 && v35->vci.format == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && v35->vci.viewType == VK_IMAGE_VIEW_TYPE_3D);
        CHECK(g_vol->gpu_written); CHECK_EQ(etr_vkn_view_stat("exact"), 1); CHECK_EQ(etr_vkn_view_stat("force3d"), 2);
    }
    // the bindless program: the heap sets at 1 and 2 ([2.3 26.11] the shared mock models sets 0..3 now: no complaint)
    //  (on a scratch recording of context 8 that is never submitted)
    const int e0 = mk_errors;
    const VkCommandBuffer keep = g_rec[1].cb; g_rec[1].cb = new_cb(); const VkCommandBuffer scratch = g_rec[1].cb;
    NAT("nvnCommandBufferBindProgram", f_prog)(c2, g_prog[1], NVN_SHADER_STAGE_COMPUTE_BIT);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c2, 1, 1, 1);
    CHECK_EQ(count_ops(scratch, MK_E_DISPATCH), 1); CHECK_EQ(count_ops(scratch, MK_E_BIND_SETS), 2); CHECK_EQ(mk_errors, e0); mk_errors = e0;
    const mk_ev *hb = last_op(scratch, MK_E_BIND_SETS); CHECK(hb && hb->u[1] == 1 && hb->u[2] == 2 && hb->a[1] == MK_H(vkn_heap_set(g_th)));
    g_rec[1].cb = keep;
    // the end of the frame: the host barrier, then the journal must be legal
    etr_vkn_ops_end_of_frame(&g_rec[0]);
    b = last_op(cb, MK_E_BARRIER); CHECK(b && b->u[1] == VK_PIPELINE_STAGE_HOST_BIT && b->u[3] == VK_ACCESS_HOST_READ_BIT);
    const int ve0 = mk_val_errors;
    submit(cb); submit(cb2);
    CHECK_EQ(mk_val_errors, ve0);
    // a new recording of context 2: an empty table, the pipeline bound again
    g_rec[0].cb = new_cb(); cb = g_rec[0].cb; g_since = mk_seq; images_to_layouts(cb);
    NAT("nvnCommandBufferBindProgram", f_prog)(c, g_prog[0], NVN_SHADER_STAGE_COMPUTE_BIT);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);
    CHECK(etr_vkn_ops_state(2)->ub[5][0].addr == 0 && etr_vkn_ops_state(2)->cb == cb);
    CHECK_EQ(count_ops(cb, MK_E_BIND_PIPE), 1); CHECK_EQ(count_ops(cb, MK_E_DISPATCH), 1);
    submit(cb); CHECK_EQ(mk_val_errors, ve0);
    // [С4/1 26.11] crash27: the SAME VkCommandBuffer recorded again (the engine's ring of 2), a new serial: the table and the pipeline again
    { const VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; vkResetCommandBuffer(cb, 0); vkBeginCommandBuffer(cb, &bi); }
    g_rec[0].serial++; g_since = mk_seq; images_to_layouts(cb);
    NAT("nvnCommandBufferBindProgram", f_prog)(c, g_prog[0], NVN_SHADER_STAGE_COMPUTE_BIT);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);
    CHECK_EQ(count_ops(cb, MK_E_BIND_PIPE), 1); CHECK_EQ(count_ops(cb, MK_E_BIND_SETS), 1); CHECK_EQ(count_ops(cb, MK_E_DISPATCH), 1);
    CHECK_EQ(etr_vkn_ops_stat("rec_reuse"), 1); CHECK(etr_vkn_ops_state(2)->rid == g_rec[0].serial);
    submit(cb); CHECK_EQ(mk_val_errors, ve0);
    // no recorder (another command buffer): nothing, counted
    uint8_t other[64]; NAT("nvnCommandBufferBarrier", f_bar)(other, 0x31); CHECK_EQ(etr_vkn_ops_stat("Barrier.norec"), 1);
    // the census lines
    etr_vkn_ops_census();
    // [3.9] the self-test: the mock runs no shader, so every pool use must FAIL (the test proves the check sees stale memory)
    const int fails = etr_vkn_comp_selftest();
    int uses = 0; for (int u = 0; u < VKN_PU_N; u++) uses += vkn_pool_use_type(u) >= 0;
    CHECK(uses > 0); CHECK_EQ(fails, uses);
    CHECK_EQ(mk_val_errors, ve0);
    CHECK_EQ(mk_errors, 0);
}

// sync2: barriers through the device's vkCmdPipelineBarrier2
static void test_sync2(void) {
    vkn_sync_init(fake_barrier2, 0, 0);
    CHECK(vkn_sync2());
    VkCommandBuffer cb = new_cb(); g_since = mk_seq;
    vkn_dep d; CHECK(etr_vkn_nvn_barrier_dep(0x29, 1, &d));
    vkn_cmd_dep(cb, &d);
    const mk_ev *b = last_op(cb, MK_E_BARRIER); CHECK(b && b->u[7] == 2 && (b->u[1] & VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT)); CHECK_EQ(g_b2, 1);
    vkn_sync_stats s; vkn_sync_stats_get(&s); CHECK(s.deps2 == 1 && s.deps1 > 0);
    vkn_sync_init(NULL, 0, 0);
}

// ================================================================================================================ DM_VK_NATIVE_BARRIER=2 / 3
static void test_bar(int level) {
    char v[4]; snprintf(v, sizeof v, "%d", level); setenv("DM_VK_NATIVE_BARRIER", v, 1);
    snprintf(g_dir, sizeof g_dir, "/tmp/etr_vkn_ops_test_b%d_%d", level, (int)getpid()); mkdir(g_dir, 0755);
    g_mode_t = 1; setup_device(0); bundles(); mk_validate_on = 1;
    etr_vkn_ops_install(NULL, 0); CHECK_EQ(etr_vkn_ops_barrier_level(), level);
    { int nat = 0; for (int i = 0; i < g_nreg; i++) nat += g_reg[i].fn != NULL; CHECK_EQ(nat, 13); CHECK(!find("nvnCommandBufferReportCounter") && !find("nvnCommandBufferWaitEvent")); }   // visibility on the old HLE by default
    set_shaders(0, 1); etr_vkn_comp_drain();
    g_rec[0] = (struct etr_vkn_rec){new_cb(), 0, 0, 0, 0}; VkCommandBuffer cb = g_rec[0].cb; void *c = g_nvncb[0]; g_since = mk_seq;
    images_to_layouts(cb);
    ubo_words(0x1000, A(0x8000), 0x100); const NVNbufferRange ub = {A(0x1000), 0x400};
    NAT("nvnCommandBufferBindProgram", f_prog)(c, g_prog[0], NVN_SHADER_STAGE_COMPUTE_BIT); NAT("nvnCommandBufferBindUniformBuffers", f_ubos)(c, 5, 0, 1, &ub);
    const int b0 = count_ops(cb, MK_E_BARRIER);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);
    CHECK_EQ(count_ops(cb, MK_E_BARRIER) - b0, level == 2 ? 1 : 0);
    NAT("nvnCommandBufferBarrier", f_bar)(c, 0x12);
    const mk_ev *b = last_op(cb, MK_E_BARRIER);
    if (level == 3) CHECK(b && b->u[0] == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT && b->u[1] == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    else CHECK(b && b->u[0] != VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    submit(cb); CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}

// ================================================================================================================ verify (mode 2)
static int g_hle[8];
static void h_prog(void *c, const void *p, int s) { (void)c; (void)p; (void)s; g_hle[0]++; }
static void h_ubos(void *c, int st, int f, int n, const NVNbufferRange *r) { (void)c; (void)st; (void)f; (void)n; (void)r; g_hle[1]++; }
static void h_disp(void *c, int x, int y, int z) { (void)c; (void)x; (void)y; (void)z; g_hle[2]++; }
static void h_bar(void *c, int b) { (void)c; (void)b; g_hle[3]++; }
static void h_clr(void *c, uint64_t a, size_t n, uint32_t v) { (void)c; (void)a; (void)n; (void)v; g_hle[4]++; }
static void test_verify(void) {
    snprintf(g_dir, sizeof g_dir, "/tmp/etr_vkn_ops_test_v_%d", (int)getpid()); mkdir(g_dir, 0755);
    g_mode_t = 2; setup_device(0); bundles();
    setenv("DM_VK_NATIVE_OPSCHECK", "1", 1);
    enum { IMG = 0x80d0000 };
    uint8_t *base = mmap(NULL, IMG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    static uint8_t ctxobj[3][0x998] __attribute__((aligned(16)));
    for (int i = 0; i < 3; i++) { const uint64_t p = (uint64_t)(uintptr_t)ctxobj[i]; memcpy(base + 0x788ab20 + 8 * (i + 4), &p, 8); }   // contexts 4, 5, 6
    etr_vkn_ops_install(base, IMG);
    int wraps = 0; for (int i = 0; i < g_nreg; i++) wraps += g_reg[i].wrap != NULL;
    CHECK_EQ(wraps, 9 + 1);   // the verify wrappers + SetShaders
    for (int i = 0; i < g_nreg; i++) CHECK(g_reg[i].fn == NULL);
    *find("nvnCommandBufferBindProgram")->old = (void *)h_prog; *find("nvnCommandBufferBindUniformBuffers")->old = (void *)h_ubos;
    *find("nvnCommandBufferDispatchCompute")->old = (void *)h_disp; *find("nvnCommandBufferBarrier")->old = (void *)h_bar; *find("nvnCommandBufferClearBuffer")->old = (void *)h_clr;
    set_shaders(0, 1); etr_vkn_comp_drain();
    void *c = ctxobj[1] + 0x868;   // context 5, slot 1
    ubo_words(0x1000, A(0x8000), 0x100); const NVNbufferRange ub = {A(0x1000), 0x400};
    ((f_prog)find("nvnCommandBufferBindProgram")->wrap)(c, g_prog[0], NVN_SHADER_STAGE_COMPUTE_BIT);
    ((f_ubos)find("nvnCommandBufferBindUniformBuffers")->wrap)(c, 5, 0, 1, &ub);
    ((f_disp)find("nvnCommandBufferDispatchCompute")->wrap)(c, 1, 1, 1);
    ((f_bar)find("nvnCommandBufferBarrier")->wrap)(c, 0x31);
    ((f_clr)find("nvnCommandBufferClearBuffer")->wrap)(c, A(0x3000), 8, 0);
    CHECK(g_hle[0] == 1 && g_hle[1] == 1 && g_hle[2] == 1 && g_hle[3] == 1 && g_hle[4] == 1);   // today's functions ran
    CHECK(etr_vkn_ops_state(5)->cs_prog == g_prog[0] && etr_vkn_ops_state(5)->ub[5][0].addr == A(0x1000));
    CHECK_EQ(etr_vkn_comp_stat("verify"), 1); CHECK_EQ(etr_vkn_ops_stat("DispatchCompute.fails"), 0); CHECK_EQ(etr_vkn_comp_stat("disp"), 0);
    ((f_prog)find("nvnCommandBufferBindProgram")->wrap)(c, g_prog[4], NVN_SHADER_STAGE_COMPUTE_BIT);
    ((f_disp)find("nvnCommandBufferDispatchCompute")->wrap)(c, 1, 1, 1);
    CHECK_EQ(etr_vkn_ops_stat("DispatchCompute.fails"), 1); CHECK_EQ(etr_vkn_comp_stat("vfail_noprog"), 1);
    uint8_t lone[64]; ((f_disp)find("nvnCommandBufferDispatchCompute")->wrap)(lone, 1, 1, 1); CHECK_EQ(etr_vkn_ops_stat("DispatchCompute.norec"), 1);   // no context
    etr_vkn_ops_census();
    CHECK_EQ(mk_errors, 0);
}

static void test_verify_off(void) {   // DM_VK_NATIVE=2 without DM_VK_NATIVE_OPSCHECK: nothing of the package is in the way of the old path
    g_mode_t = 2; unsetenv("DM_VK_NATIVE_OPSCHECK"); setup_device(0);
    etr_vkn_ops_install(NULL, 0);
    CHECK_EQ(g_nreg, 0); CHECK_EQ(etr_vkn_ops_barrier_level(), 1);
    CHECK_EQ(mk_errors, 0);
}
// ================================================================================================================ [wide ballot 26.11]
static void test_wide(void) {
    snprintf(g_dir, sizeof g_dir, "/tmp/etr_vkn_ops_wide_%d", (int)getpid()); mkdir(g_dir, 0755);
    setenv("DM_VK_NATIVE_WIDEBALLOT_EVERY", "4", 1); setenv("DM_VK_NATIVE_SSBO_WIDEN", "0", 1);   // (wide compare copies SSBO range; keep 0x100)
    g_mode_t = 1; setup_device(1); bundles();
    // bundle 7: support + an SSBO from uniform words + uniform slot 0 (a list writer without images)
    static uint8_t ctrl7[0x880], prog7[112] __attribute__((aligned(16))); memset(ctrl7, 0x37, sizeof ctrl7);
    const xb b7[] = {{5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 1392, 1, ~0u, ~0u, 0}, {11, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, 0, 11, 3u << 16 | 4, ~0u, 0},
                     {23, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 2, 0, ~0u, 0}};
    spv_with((const uint32_t[][2]){{40, 5}, {41, 11}, {42, 23}}, 3);
    g_wide_key[0] = write_bundle(ctrl7, 5, b7, 3, 0, g_spv, g_nspv);
    { char k0[17]; xbg_shader_control_key(g_ctrl[0], k0); g_wide_key[1] = strtoull(k0, NULL, 16); }   // bundle 0: has a storage image
    g_wide_t = 2;
    mk_validate_on = 1;
    etr_vkn_ops_install(NULL, 0);
    reg *r = find("nvnProgramSetShaders"); CHECK(r && r->wrap);
    *r->old = (void *)hle_pset;
    { NVNshaderData sd[1]; memset(sd, 0, sizeof sd); sd[0].control = ctrl7; ((fn_pset)r->wrap)(prog7, 1, sd); }
    set_shaders(0, 1);
    etr_vkn_comp_drain();
    CHECK_EQ(etr_vkn_comp_stat("ready"), 2); CHECK_EQ(etr_vkn_comp_stat("wide"), 2); CHECK_EQ(etr_vkn_comp_stat("wv_twins"), 2); CHECK_EQ(etr_vkn_comp_stat("wv_twin_fail"), 0);
    {   // [3.13] image id 4 = a vkn_img (RGBA8 16x16, storage): the storage image of bundle 0 gets compared
        vkn_img_desc vd; memset(&vd, 0, sizeof vd); vd.type = VK_IMAGE_TYPE_2D; vd.format = VK_FORMAT_R8G8B8A8_UNORM; vd.w = 16; vd.h = 16; vd.d = 1; vd.layers = 1; vd.levels = 1;
        vd.samples = VK_SAMPLE_COUNT_1_BIT; vd.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
        g_img4 = vkn_img_create(&vd, 44, NULL); CHECK(g_img4 && vkn_img_bind(g_img4));
        vkn_view_desc v4; memset(&v4, 0, sizeof v4); v4.type = VK_IMAGE_VIEW_TYPE_2D; v4.format = vd.format; v4.levels = 1; v4.layers = 1; v4.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        if (g_img4) { g_view[1] = vkn_img_view(g_img4, &v4); g_img[1] = g_img4->img; } CHECK(g_view[1] != VK_NULL_HANDLE);
    }
    g_rec[0] = (struct etr_vkn_rec){new_cb(), 2, 0, 0, 0};
    VkCommandBuffer cb = g_rec[0].cb; void *c = g_nvncb[0];
    g_since = mk_seq;
    images_to_layouts(cb);
    ubo_words(0x1000, A(0x8000), 0x100);
    const NVNbufferRange ub = {A(0x1000), 0x400};
    NAT("nvnCommandBufferBindUniformBuffers", f_ubos)(c, 5, 0, 1, &ub);
    NAT("nvnCommandBufferBindProgram", f_prog)(c, prog7, NVN_SHADER_STAGE_COMPUTE_BIT);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 4, 1, 1);
    CHECK_EQ(count_ops(cb, MK_E_DISPATCH), 3);    // the twin, the real one, the compare shader (one storage buffer)
    CHECK_EQ(count_ops(cb, MK_E_COPY_BUF), 2);    // in (for the twin), out (the real result)
    CHECK_EQ(count_ops(cb, MK_E_PUSH), 1);
    CHECK(count_ops(cb, MK_E_BIND_PIPE) >= 3);
    CHECK_EQ(etr_vkn_comp_stat("wv_disp"), 1);
    const mk_ev *cp = last_op(cb, MK_E_COPY_BUF); CHECK(cp && cp->a[0] == MK_H(g_pool->buf) && cp->off[0] == g_pool->buf_off + 0x8000 && cp->off[2] == 0x100);   // the real SSBO, out
    void *res1 = etr_vkn_comp_wv_last(); CHECK(res1 != NULL);
    // the next dispatch binds everything again (the compare shader had another layout)
    const int binds0 = count_ops(cb, MK_E_BIND_SETS);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);
    CHECK_EQ(count_ops(cb, MK_E_DISPATCH), 6); CHECK(count_ops(cb, MK_E_BIND_SETS) > binds0);
    void *res2 = etr_vkn_comp_wv_last(); CHECK(res2 && res2 != res1);
    if (res2) ((uint32_t *)res2)[0] = 0x1234;     // as if the twin's words differed
    // [3.13] the storage image of bundle 0: compared now - the twin on a scratch image of the same shape (image -> image copy before it),
    // both ranges into blocks after the real dispatch (image -> buffer x 2), the compare shader once a buffer / image
    const int ci0 = count_ops(cb, MK_E_COPY_IMG);   // (image -> buffer copies are logged by the mock only with mk_depth_on)
    NAT("nvnCommandBufferBindProgram", f_prog)(c, g_prog[0], NVN_SHADER_STAGE_COMPUTE_BIT);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);
    CHECK_EQ(count_ops(cb, MK_E_DISPATCH), 10); CHECK_EQ(etr_vkn_comp_stat("wv_skip_img"), 0);   // twin, real, compare x 2 (the SSBO, the image) CHECK_EQ(etr_vkn_comp_stat("wv_img"), 1);
    CHECK_EQ(count_ops(cb, MK_E_COPY_IMG) - ci0, 1);
    // sampling: dispatches 3..8 of bundle 7 compared (the first 8), then every 4th (DM_VK_NATIVE_WIDEBALLOT_EVERY=4)
    NAT("nvnCommandBufferBindProgram", f_prog)(c, prog7, NVN_SHADER_STAGE_COMPUTE_BIT);
    for (int i = 0; i < 10; i++) NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);   // n = 2..11
    CHECK_EQ(etr_vkn_comp_stat("wv_disp"), 2 + 1 + 6 + 1);   // [3.13] + the image one; n = 2..7 (first 8) and n = 8 (8 % 4 == 0); n = 9, 10, 11 not
    submit(cb);
    vkn_retire_all();
    CHECK_EQ(etr_vkn_comp_stat("wv_ne"), 1); CHECK_EQ(etr_vkn_comp_stat("wv_eq"), 9);   // [3.13] the image one equal (the mock copies nothing: both blocks zero)
    etr_vkn_comp_census();
    CHECK_EQ(mk_errors, 0);
}
// [fast40] DM_VK_NATIVE_SSBO_WIDEN=0 keeps the legacy word+2 / 256 KB cap behaviour
static void test_ssbo_widen0(void) {
    snprintf(g_dir, sizeof g_dir, "/tmp/etr_vkn_ops_w0_%d", (int)getpid()); mkdir(g_dir, 0755);
    setenv("DM_VK_NATIVE_SSBO_WIDEN", "0", 1);
    g_mode_t = 1; setup_device(1); bundles(); mk_validate_on = 1;
    etr_vkn_ops_install(NULL, 0);
    set_shaders(0, 1); etr_vkn_comp_drain();
    g_rec[0] = (struct etr_vkn_rec){new_cb(), 2, 0, 0, 0}; VkCommandBuffer cb = g_rec[0].cb; void *c = g_nvncb[0]; g_since = mk_seq;
    images_to_layouts(cb);
    ubo_words(0x1000, A(0x8000), 0x100); const NVNbufferRange ub = {A(0x1000), 0x400};
    NAT("nvnCommandBufferBindProgram", f_prog)(c, g_prog[0], NVN_SHADER_STAGE_COMPUTE_BIT);
    NAT("nvnCommandBufferBindUniformBuffers", f_ubos)(c, 5, 0, 1, &ub);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);
    const mk_ev *bs = last_op(cb, MK_E_BIND_SETS);
    const mk_dw *dw = bs ? mk_set_dw((VkDescriptorSet)(uintptr_t)bs->a[1], 11, 0) : NULL;
    CHECK(dw && dw->range == 0x100); CHECK_EQ(etr_vkn_comp_stat("ssbo_size"), 1);
    ubo_words(0x1000, A(0x8000), 0xffffffffu);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 1, 1, 1);
    bs = last_op(cb, MK_E_BIND_SETS); dw = bs ? mk_set_dw((VkDescriptorSet)(uintptr_t)bs->a[1], 11, 0) : NULL;
    CHECK(dw && dw->range == 256 * 1024); CHECK_EQ(etr_vkn_comp_stat("ssbo_rest"), 1);
    submit(cb); CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}
// ---------------------------------------------------------------- [5.6 2.12] our cluster binning (hle_etr_vkn_clu.c)
static int count_modules_of(size_t bytes) {   // live shader modules of this code size
    int n = 0; pthread_mutex_lock(&mk_mu);
    for (uint32_t i = 0; i < mk_nobj; i++) { const mk_obj *o = mk_obj_tab[i]; if (o->kind == MK_SMOD && o->live && o->size == bytes) n++; }
    pthread_mutex_unlock(&mk_mu); return n;
}
static void test_clu(int mode) {
    snprintf(g_dir, sizeof g_dir, "/tmp/etr_vkn_ops_clu%d_%d", mode, (int)getpid()); mkdir(g_dir, 0755);
    char mv[4]; snprintf(mv, sizeof mv, "%d", mode); setenv("DM_VK_NATIVE_CLUSTER", mv, 1);
    setenv("DM_VK_NATIVE_WIDEBALLOT_EVERY", "4", 1); setenv("DM_VK_NATIVE_SSBO_WIDEN", "0", 1);   // (the bound range = the size word)
    g_mode_t = 1; setup_device(1); bundles();
    // the bin's table (5ffdc1511671ad21): support 5, 16 storage buffers 11 + 6 i from words 16 + 4 i of uniform slot 0 (address, size at +2),
    // the two decal depth maps 107 / 113 (texture 3, sampler 2), the pools 119 / 125, uniform slot 0 as c5 at 131, c1 at 137
    static uint8_t ctrl[0x880], prog[112] __attribute__((aligned(16))); memset(ctrl, 0x38, sizeof ctrl);
    xb b[23]; int nb = 0;
    b[nb++] = (xb){5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 1392, 1, ~0u, ~0u, 0};
    for (uint32_t i = 0; i < 16; i++) b[nb++] = (xb){11 + 6 * i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, 0, 11, 3u << 16 | (16 + 4 * i), ~0u, 0};
    b[nb++] = (xb){107, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, 9, 3u << 16 | 8, 3u << 16 | 9, 2u << 20 | 0x80000100u};
    b[nb++] = (xb){113, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, 9, 3u << 16 | 8, 3u << 16 | 9, 2u << 20 | 0x80000100u};
    b[nb++] = (xb){119, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64, 0, 12, 0, ~0u, 0x80000100u};
    b[nb++] = (xb){125, VK_DESCRIPTOR_TYPE_SAMPLER, 64, 0, 13, 0, ~0u, 0};
    b[nb++] = (xb){131, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 2, 0, ~0u, 0};
    b[nb++] = (xb){137, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 4, 0, ~0u, 0};
    spv_with((const uint32_t[][2]){{40, 5}, {50, 119}, {51, 125}}, 3);   // (the game's words: their pool arrays move to sets 1 / 2)
    const uint64_t key = write_bundle(ctrl, 5, b, (uint32_t)nb, 256, g_spv, g_nspv);
    etr_vkn_clu_test_reset(key);
    CHECK_EQ(etr_vkn_clu_mode(), mode);
    size_t own_n = 0; const uint32_t *own = etr_vkn_clu_words(key, &own_n);
    CHECK(mode ? own != NULL && own_n > 1000 : own == NULL);
    if (mode) { uint32_t ob[8]; CHECK_EQ(etr_vkn_clu_outputs(key, ob, 8), 4); CHECK(ob[0] == 71 && ob[1] == 83 && ob[2] == 95 && ob[3] == 101); }
    mk_validate_on = 1;
    etr_vkn_ops_install(NULL, 0);
    reg *r = find("nvnProgramSetShaders"); CHECK(r && r->wrap);
    *r->old = (void *)hle_pset;
    { NVNshaderData sd[1]; memset(sd, 0, sizeof sd); sd[0].control = ctrl; ((fn_pset)r->wrap)(prog, 1, sd); }
    etr_vkn_comp_drain();
    CHECK_EQ(etr_vkn_comp_stat("ready"), 1);
    const size_t ours = own_n * 4;
    CHECK_EQ(etr_vkn_clu_stat(ETR_CLU_N_BUILT), mode == 1); CHECK_EQ(etr_vkn_clu_stat(ETR_CLU_N_TWIN), mode == 2); CHECK_EQ(etr_vkn_clu_stat(ETR_CLU_N_FAIL), 0);
    if (mode) CHECK_EQ(count_modules_of(ours), 1);   // =1 the pipeline's module, =2 the twin's (the game's is the bundle's words)
    CHECK_EQ(count_modules_of(g_nspv * 4), mode == 1 ? 0 : 1);
    // slot 0's words: the depth maps (texture 3 | sampler 2); inputs at 0x20000 + 0x400 i; the outputs s10 / s12 side by side, s14 / s15 over one range
    uint32_t *w = (uint32_t *)(g_mem + 0x1000); memset(w, 0, 0x400);
    w[8] = 3; w[9] = 2;
    for (uint32_t i = 0; i < 16; i++) {
        uint64_t a = A(0x20000 + 0x400 * i); uint32_t n = 0x400;
        if (i == 10) { a = A(0x10000); n = 0x100; } else if (i == 12) { a = A(0x10100); n = 0x100; }
        else if (i == 14) { a = A(0x40000); n = 0x100; } else if (i == 15) { a = A(0x40000); n = 0x40; }
        w[16 + 4 * i] = (uint32_t)a; w[17 + 4 * i] = (uint32_t)(a >> 32); w[18 + 4 * i] = n;
    }
    g_rec[0] = (struct etr_vkn_rec){new_cb(), 6, 0, 0, 0};
    VkCommandBuffer cb = g_rec[0].cb; void *c = g_nvncb[0];
    g_since = mk_seq;
    images_to_layouts(cb);
    const NVNbufferRange ub = {A(0x1000), 0x400};
    NAT("nvnCommandBufferBindUniformBuffers", f_ubos)(c, 5, 0, 1, &ub);
    NAT("nvnCommandBufferBindProgram", f_prog)(c, prog, NVN_SHADER_STAGE_COMPUTE_BIT);
    NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 3, 7, 3);
    CHECK_EQ(etr_vkn_comp_stat("fail_set") + etr_vkn_comp_stat("fail_ssbo") + etr_vkn_comp_stat("fail_ubo") + etr_vkn_comp_stat("fail_failed"), 0);
    CHECK_EQ(etr_vkn_clu_stat(ETR_CLU_N_DISP), mode == 1);
    if (mode != 2) {
        CHECK_EQ(count_ops(cb, MK_E_DISPATCH), 1); CHECK_EQ(count_ops(cb, MK_E_COPY_BUF), 0); CHECK_EQ(etr_vkn_comp_stat("wv_disp"), 0);
    } else {
        CHECK_EQ(count_ops(cb, MK_E_DISPATCH), 4);    // the twin, the real one, a compare for each of the two joined ranges
        CHECK_EQ(count_ops(cb, MK_E_COPY_BUF), 4);    // two joined ranges in (for the twin), the same two out (the real result)
        CHECK_EQ(etr_vkn_comp_stat("wv_k4_disp"), 1); CHECK_EQ(etr_vkn_comp_stat("wv_out_skip"), 0);
        // the twin's set (the first compute set bound after the copies): the outputs in two ring blocks, at their places; the inputs where they lie
        const mk_dw *o10 = NULL, *o12 = NULL, *o14 = NULL, *o15 = NULL, *i9 = NULL;
        for (uint64_t sq = g_since; sq < mk_seq && !o10; sq++) {
            const mk_ev *e = mk_ev_at(sq);
            if (!e || e->cb != cb || e->op != MK_E_BIND_SETS) continue;
            const VkDescriptorSet st = (VkDescriptorSet)(uintptr_t)e->a[1];
            const mk_dw *d10 = mk_set_dw(st, 71, 0);
            if (d10 && d10->buf != g_pool->buf) { o10 = d10; o12 = mk_set_dw(st, 83, 0); o14 = mk_set_dw(st, 95, 0); o15 = mk_set_dw(st, 101, 0); i9 = mk_set_dw(st, 65, 0); }
        }
        CHECK(o10 && o12 && o14 && o15 && i9);
        if (o10 && o12 && o14 && o15 && i9) {
            CHECK(o10->buf == o12->buf); CHECK_EQ(o12->off - o10->off, 0x100); CHECK_EQ(o10->range, 0x100);
            CHECK(o14->buf == o15->buf); CHECK_EQ(o14->off, o15->off); CHECK_EQ(o15->range, 0x40);
            CHECK(i9->buf == g_pool->buf); CHECK_EQ(i9->off, g_pool->buf_off + 0x20000 + 0x400 * 9);
        }
        void *res = etr_vkn_comp_wv_last(); CHECK(res != NULL);
        NAT("nvnCommandBufferDispatchCompute", f_disp)(c, 3, 7, 3);
        void *res2 = etr_vkn_comp_wv_last(); CHECK(res2 && res2 != res);
        if (res2) ((uint32_t *)res2)[8 + 6] = 3;   // the second joined range: 3 words differ by position (the multiset words untouched)
    }
    submit(cb);
    vkn_retire_all();
    CHECK_EQ(etr_vkn_clu_stat(ETR_CLU_N_CMP), mode == 2 ? 2 : 0);
    CHECK_EQ(etr_vkn_clu_stat(ETR_CLU_N_EQ), mode == 2); CHECK_EQ(etr_vkn_clu_stat(ETR_CLU_N_NE), mode == 2);
    etr_vkn_comp_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}
static void t_clu0(void) { test_clu(0); }
static void t_clu1(void) { test_clu(1); }
static void t_clu2(void) { test_clu(2); }
static int run_child(void (*fn)(void), const char *name) {
    fflush(stdout); fflush(stderr);
    const pid_t p = fork();
    if (!p) { g_checks = g_fails = 0; fn(); printf("%s: %d checks, %d failed\n", name, g_checks, g_fails); fflush(stdout); _exit(g_fails ? 1 : 0); }
    int st = 0; waitpid(p, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : 1;
}
static void t_bar2(void) { test_bar(2); }
static void t_bar3(void) { test_bar(3); }
static void t_native(void) { test_native(); test_sync2(); }
int main(void) {
    test_pure();
    mk_dyn_check = 1;   // [ubo 29.11] the mock checks every dynamic offset (aligned, inside its buffer)
    int bad = 0;
    bad += run_child(t_native, "native");
    bad += run_child(t_bar2, "barrier 2");
    bad += run_child(t_bar3, "barrier 3");
    bad += run_child(test_verify, "verify");
    bad += run_child(test_verify_off, "verify off");
    bad += run_child(test_wide, "wide");   // [wide ballot 26.11]
    bad += run_child(test_ssbo_widen0, "ssbo widen 0");   // [fast40]
    bad += run_child(t_clu0, "clu 0"); bad += run_child(t_clu1, "clu 1"); bad += run_child(t_clu2, "clu 2");   // [5.6 2.12]
    printf("etr_vkn_ops_test: pure %d checks, %d failed; children failed %d -> %s\n", g_checks, g_fails, bad, g_fails || bad ? "FAILED" : "ok");
    return g_fails || bad ? 1 : 0;
}
