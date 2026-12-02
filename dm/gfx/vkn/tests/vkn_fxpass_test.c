// [ETERNAL route B] [5.8 2.12] Host test of DM_VK_NATIVE_FXPASS (dm/gfx/vkn/vkn_rpass.h "[5.8 2.12]": depth and stencil are separate image
// subresources) against the mock Vulkan of tests/vkn_mock_vk.h with mk_ds_aspects = 1: its validator applies Vulkan's feedback rule per
// aspect (a subpass may sample the depth aspect of its GENERAL depth / stencil attachment while it writes the stencil aspect, never the
// aspect it samples), its depth content model keeps the DEPTH PLANE of the D24_UNORM_S8_UINT image (a stencil write changes no depth
// texel), and its reader journal records, for every draw that samples that image, the depth texels it sees as a TILE GPU shows them.
//   The frame (one context, 64x64 RGBA8 + 64x64 D24S8, the game's format): opaque - a depth clear (CLEAR load) and 3 depth writers W; an
//   engine barrier; the transparent stream on the same targets:
//     N T M T T M N T S T P Z T M T
//   N: depth test only (an additive particle); T: depth test, samples the DEPTH view (soft particle); M: samples the DEPTH view and writes
//   the STENCIL only (REPLACE; the play-1202 kind that sat alone in its pass, ~10 a frame at the spot); S: writes the stencil only;
//   P: samples the STENCIL view; Z: writes depth (a decal).
//   =0 / =2 (5.17's one-bit rules): every M and S after in-place reads ends the pass (4), every T after them too (4), Z after reads (1) and
//   the T after Z (1): 12 passes a frame. =1: M / S / the T after them stay (writers kept 5, reads kept 6 a frame - Z after the P too: P
//   sampled the stencil, Z writes the depth), P after the stencil writes ends it (a read of the written aspect) and the T after Z:
//   4 passes a frame.
// Checks: the depth plane after every frame and the reader journal EQUAL in =0 / =1 / =2, no read where a tile GPU and a sysmem GPU see
// other texels, the validator clean in all three (per aspect); the census (fx_end by category, fx_why, kept / would, fx_rw); the 5.17
// counters unchanged where nothing reads; two controls - =1 under the ONE-BIT validator (mk_ds_aspects = 0) names the kept subpasses (so the
// gain rests on the per-aspect rule, nothing else), and a liar (a depth writer that says "stencil only") is named by the per-aspect
// validator and splits the tile / sysmem views.
// Ends with "vkn_fxpass_test: N checks passed" (exit 0). Build + run: tests/vkn_host_test.sh (VKN_ONLY=vkn_fxpass_test).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vkn_mock_vk.h"
#include "../vkn.h"
#include "../vkn_mt.h"
#include "../vkn_mtf.h"
#include "../vkn_rpass.h"
#include "../vkn_heap.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); g_checks++; \
    if (a_ != b_) { g_fails++; printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); } } while (0)

int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; return 0;
}
enum { NCTX = 1, FRAMES = 6, W = 64, H = 64 };
static const char *const k_ctx[NCTX] = {"EMISSIVE_BLEND"};
static const char *const k_kind[2] = {"BeginRecording", "EndRecording"};
enum { RT = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
       DS = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT };
static const VkFormat ZF = VK_FORMAT_D24_UNORM_S8_UINT;

static vkn_img *mkimg(VkFormat f, VkImageUsageFlags u, uint64_t id) {
    vkn_img_desc d; memset(&d, 0, sizeof d);
    d.type = VK_IMAGE_TYPE_2D; d.format = f; d.w = W; d.h = H; d.d = 1; d.layers = 1; d.levels = 1; d.samples = VK_SAMPLE_COUNT_1_BIT; d.usage = u;
    vkn_img *im = vkn_img_create(&d, id, NULL);
    if (im) vkn_img_bind(im);
    return im;
}
// the pipelines (what each draw kind's state word builds): W / Z depth write; N test only; T test + the sampled set; M the sampled set + a
// stencil REPLACE; S a stencil REPLACE; P test + the sampled set (its set holds the stencil view)
enum { P_W, P_N, P_T, P_M, P_S, P_NUM };
static VkPipeline g_pipe[P_NUM]; static VkPipelineLayout g_pl0, g_plt; static VkDescriptorSetLayout g_dsl; static VkDescriptorPool g_dpool; static VkSampler g_smp;
static void make_pipes(void) {
    const vkn_dev *d = vkn_device();
    const VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    CHECK_EQ(vkCreatePipelineLayout(d->dev, &lci, NULL, &g_pl0), VK_SUCCESS);
    const VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    const VkDescriptorSetLayoutCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b};
    CHECK_EQ(vkCreateDescriptorSetLayout(d->dev, &dci, NULL, &g_dsl), VK_SUCCESS);
    const VkPipelineLayoutCreateInfo tci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dsl};
    CHECK_EQ(vkCreatePipelineLayout(d->dev, &tci, NULL, &g_plt), VK_SUCCESS);
    const VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32};
    const VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 32, .poolSizeCount = 1, .pPoolSizes = &ps};
    CHECK_EQ(vkCreateDescriptorPool(d->dev, &pci, NULL, &g_dpool), VK_SUCCESS);
    const VkSamplerCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    CHECK_EQ(vkCreateSampler(d->dev, &sci, NULL, &g_smp), VK_SUCCESS);
    static const uint32_t code[8] = {0x07230203, 0x00010000, 0, 1, 0, 0, 0, 0};
    const VkShaderModuleCreateInfo mci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof code, .pCode = code};
    VkShaderModule vs = VK_NULL_HANDLE; CHECK_EQ(vkCreateShaderModule(d->dev, &mci, NULL, &vs), VK_SUCCESS);
    vkn_rp_info in; memset(&in, 0, sizeof in); in.ncolor = 1; in.color[0] = VK_FORMAT_R8G8B8A8_UNORM; in.depth = ZF; in.samples = VK_SAMPLE_COUNT_1_BIT;
    const VkRenderPass rp = vkn_rp_compatible(&in); CHECK(rp != VK_NULL_HANDLE);
    const VkPipelineShaderStageCreateInfo st = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"};
    const VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    const VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    const VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1.0f};
    const VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    const VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xf};
    const VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba};
    const VkDynamicState dy[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineDynamicStateCreateInfo dyn = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dy};
    const VkStencilOpState rep = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS, 0xff, 0xff, 1};
    for (int k = 0; k < P_NUM; k++) {
        const int sten = k == P_M || k == P_S;
        const VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = VK_TRUE,
                                                          .depthWriteEnable = k == P_W, .depthCompareOp = VK_COMPARE_OP_LESS, .stencilTestEnable = sten,
                                                          .front = sten ? rep : (VkStencilOpState){0}, .back = sten ? rep : (VkStencilOpState){0}};
        const VkGraphicsPipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 1, .pStages = &st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
                                                 .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &cb,
                                                 .pDynamicState = &dyn, .layout = k == P_T || k == P_M ? g_plt : g_pl0, .renderPass = rp};
        CHECK_EQ(vkCreateGraphicsPipelines(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_pipe[k]), VK_SUCCESS);
    }
}
static VkImageView g_zview, g_sview;   // the depth / the stencil view of the run's depth image (as the heap makes them: one aspect each)
static VkDescriptorSet view_set(vkn_img *dep, VkImageAspectFlags a, VkImageView *vout) {
    const vkn_dev *d = vkn_device();
    const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_dpool, .descriptorSetCount = 1, .pSetLayouts = &g_dsl};
    VkDescriptorSet s = VK_NULL_HANDLE; CHECK_EQ(vkAllocateDescriptorSets(d->dev, &ai, &s), VK_SUCCESS);
    const vkn_view_desc vd = {.type = VK_IMAGE_VIEW_TYPE_2D, .format = ZF, .base_level = 0, .levels = 1, .base_layer = 0, .layers = 1, .aspect = a};
    const VkImageView v = vkn_img_view(dep, &vd); CHECK(v != VK_NULL_HANDLE);
    vkn_view_desc back; CHECK(vkn_img_view_desc(dep, v, &back)); CHECK_EQ(back.aspect, a);   // (what the draw path looks up: ri->asp)
    *vout = v;
    const VkDescriptorImageInfo ii = {g_smp, v, vkn_rp_rest(dep)};
    const VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
    vkUpdateDescriptorSets(d->dev, 1, &w, 0, NULL);
    return s;
}
// the aspect hle_etr_vkn_draw.c fb_break says for a sampled depth target: its view's description
static int view_asp(vkn_img *dep, VkImageView v) {
    vkn_view_desc vd; if (!vkn_img_view_desc(dep, v, &vd)) return 0;
    return ((vd.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? 1 : 0) | ((vd.aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? 2 : 0);
}
// One engine draw as hle_etr_vkn_draw.c makes it: the feedback of what it samples with the view's aspect (vkn_rp_feedback_asp), what it
// writes said by aspect (vkn_rp_draw_dsa), the pass, the note of the writes by aspect, then the commands. 'X': the liar (a depth writer
// that says "stencil only").
static int g_ends_fx[VKN_RP_FX_N];
static void draw(vkn_rp_rec *r, VkCommandBuffer cb, char kind, vkn_img *dep, VkDescriptorSet zset, VkDescriptorSet sset, uint32_t salt) {
    const int rz = kind == 'T' || kind == 'M', rs_ = kind == 'P';
    int wz = kind == 'W' || kind == 'Z', ws = kind == 'M' || kind == 'S' || kind == 'X';
    if (rz || rs_) { if (vkn_rp_feedback_asp(r, dep, view_asp(dep, rz ? g_zview : g_sview))) { const int c = vkn_rp_last_fx(r); CHECK(c >= 0); if (c >= 0) g_ends_fx[c]++; } }
    if (vkn_rp_draw_dsa(r, wz, ws)) { const int c = vkn_rp_last_fx(r); CHECK(c >= 0); if (c >= 0) g_ends_fx[c]++; }
    vkn_rp_info info; CHECK_EQ(vkn_rp_inside(r, &info), 0);
    vkn_rp_note_ds_write(r, wz, ws);
    const VkViewport v = {0, 0, (float)info.w, (float)info.h, 0, 1}; const VkRect2D s = {{0, 0}, {info.w, info.h}};
    const int pk = kind == 'W' || kind == 'Z' || kind == 'X' ? P_W : kind == 'T' || kind == 'P' ? P_T : kind == 'M' ? P_M : kind == 'S' ? P_S : P_N;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pipe[pk]);
    if (rz || rs_) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_plt, 0, 1, rz ? &zset : &sset, 0, NULL);
    vkCmdSetViewport(cb, 0, 1, &v); vkCmdSetScissor(cb, 0, 1, &s);
    vkCmdDraw(cb, 3 + salt % 89, 1, 0, 0);
}
static const char *g_seq = "NTMTTMNTSTPZTMT";
static void record(vkn_rp_rec *r, VkCommandBuffer cb, int f, vkn_img *col, vkn_img *dep, VkDescriptorSet zset, VkDescriptorSet sset) {
    const vkn_rp_att c = {col, 0, 0, 0}, z = {dep, 0, 0, 0};
    vkn_rp_targets(r, 1, &c, &z);
    vkn_rp_clear_ds(r, 1, 1.0f, 1, 0);
    for (int k = 0; k < 3; k++) draw(r, cb, 'W', dep, zset, sset, (uint32_t)(f * 7 + k));
    vkn_rp_outside_why(r, VKN_RP_WHY_BARRIER);   // the engine's barrier between the opaque and the transparent part
    for (int k = 0; g_seq[k]; k++) draw(r, cb, g_seq[k], dep, zset, sset, (uint32_t)(f * 13 + k + 3));
}
static uint64_t texels(vkn_img *im) {   // the depth plane of the model
    mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)im->img);
    if (!o || !o->dpx) return 0;
    uint64_t h = 1469598103934665603ull; const uint8_t *b = (const uint8_t *)o->dpx;
    for (size_t i = 0; i < (size_t)im->d.w * im->d.h * 2; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
enum { RUNS = 5 };   // =0, =1, =2, =1 under the one-bit validator, the liar (=1)
static uint64_t g_hash[RUNS][FRAMES], g_jr[RUNS][512]; static uint32_t g_njr[RUNS]; static uint64_t g_serial[2]; static int g_verr[RUNS]; static uint64_t g_split[RUNS];
static int g_fx_run[RUNS][VKN_RP_FX_N];
static vkn_rp_stats run(int k, int mode) {
    vkn_rp_fxpass_set(mode); CHECK_EQ(vkn_rp_fxpass(), mode);
    memset(g_ends_fx, 0, sizeof g_ends_fx);
    vkn_rp_rec *rec = vkn_rp_rec_new(0);
    vkn_img *col = mkimg(VK_FORMAT_R8G8B8A8_UNORM, RT, 900 + (uint64_t)k * 2), *dep = mkimg(ZF, DS, 901 + (uint64_t)k * 2);
    CHECK(rec && col && dep);
    const VkDescriptorSet zset = view_set(dep, VK_IMAGE_ASPECT_DEPTH_BIT, &g_zview), sset = view_set(dep, VK_IMAGE_ASPECT_STENCIL_BIT, &g_sview);
    CHECK_EQ(view_asp(dep, g_zview), 1); CHECK_EQ(view_asp(dep, g_sview), 2);
    vkn_rp_stats s0; vkn_rp_stats_get(&s0);
    const int ve0 = mk_val_errors; const uint64_t sp0 = mk_rd_split; mk_rdj_n = 0;
    for (int f = 0; f < FRAMES; f++) {
        const uint32_t slot = (uint32_t)f & 1;
        if (g_serial[slot]) CHECK(vkn_mtf_wait(g_serial[slot], UINT64_MAX));
        VkCommandBuffer cb = vkn_mtf_begin(0, slot); CHECK(cb != VK_NULL_HANDLE);
        vkn_rp_rec_begin(rec, cb, slot);
        record(rec, cb, f, col, dep, zset, sset);
        vkn_rp_rec_close(rec); CHECK_EQ(vkn_mtf_end(0), 0); g_serial[slot] = vkn_mtf_queue(0);
        const uint64_t fs = vkn_mtf_queued(); CHECK_EQ(vkn_mtf_flush(), 0); CHECK(vkn_mtf_wait(fs, UINT64_MAX));
        g_hash[k][f] = texels(dep);
    }
    g_njr[k] = mk_rdj_n < 512 ? mk_rdj_n : 512; memcpy(g_jr[k], mk_rdj, sizeof(uint64_t) * g_njr[k]);
    g_verr[k] = mk_val_errors - ve0; mk_val_errors = ve0; g_split[k] = mk_rd_split - sp0;
    memcpy(g_fx_run[k], g_ends_fx, sizeof g_ends_fx);
    vkn_rp_stats s1; vkn_rp_stats_get(&s1);
    vkn_rp_stats d; uint64_t *pd = (uint64_t *)&d; const uint64_t *p1 = (const uint64_t *)&s1, *p0 = (const uint64_t *)&s0;
    for (size_t i = 0; i < sizeof d / 8; i++) pd[i] = p1[i] - p0[i];
    printf("FXPASS=%d%s: begins %llu (%.1f a frame); ends by a read / a writer: col %llu, z<-z %llu, z<-s %llu, s %llu, inplace %llu, ro z %llu, ro s %llu, ro ? %llu; kept reads %llu, "
           "writers %llu (%.3f MB), would %llu / %llu (%.3f MB); sampling draws writing depth %llu / stencil only %llu / ? %llu; model load %.3f + store %.3f MB; reads %u, "
           "tile / sysmem split %llu, validator errors %d\n", mode, k == 3 ? " (the one-bit validator)" : k == 4 ? " (the liar)" : "",
           (unsigned long long)d.begins, (double)d.begins / FRAMES, (unsigned long long)d.fx_end[VKN_RP_FX_COL][0], (unsigned long long)d.fx_end[VKN_RP_FX_Z_Z][0],
           (unsigned long long)d.fx_end[VKN_RP_FX_Z_S][0], (unsigned long long)d.fx_end[VKN_RP_FX_S][0], (unsigned long long)d.fx_end[VKN_RP_FX_INPLACE][0],
           (unsigned long long)d.fx_end[VKN_RP_FX_RO_Z][0], (unsigned long long)d.fx_end[VKN_RP_FX_RO_S][0], (unsigned long long)d.fx_end[VKN_RP_FX_RO_U][0],
           (unsigned long long)d.fx_kept_fb, (unsigned long long)d.fx_kept_ro, d.fx_kept_bytes / 1048576.0, (unsigned long long)d.fx_would_fb, (unsigned long long)d.fx_would_ro,
           d.fx_would_bytes / 1048576.0, (unsigned long long)d.fx_rw[0], (unsigned long long)d.fx_rw[1], (unsigned long long)d.fx_rw[2], d.model_load / 1048576.0,
           d.model_store / 1048576.0, g_njr[k], (unsigned long long)g_split[k], g_verr[k]);
    return d;
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    vkn_set_mode(VKN_NATIVE);
    mk_validate_on = 1; mk_fence_hold = 1; mk_depth_on = 1; mk_rdj_on = 1; mk_ds_aspects = 1;
    const uint8_t fl[2] = {VKN_MT_K_SETUP, VKN_MT_K_SETUP};
    const vkn_mt_cfg mc = {.nctx = NCTX, .ctx_name = k_ctx, .nkind = 2, .kind_name = k_kind, .kind_flags = fl};
    CHECK_EQ(vkn_mt_init(&mc), 0);
    const vkn_mtf_cfg fc = {.nctx = NCTX, .submit = VKN_MTF_SUBMIT_ONE, .gate_ms = 10};
    CHECK_EQ(vkn_mtf_init(&fc), 0);
    const vkn_heap_cfg hc = {.mem_cap = 256ull << 20, .chunk_mb = 32, .max_samplers = 8};
    CHECK_EQ(vkn_heap_init(&hc), 0);
    CHECK_EQ(vkn_rp_depth_general(), 1); CHECK_EQ(vkn_rp_rodepth_acts(), 1);
    CHECK_EQ(vkn_rp_fxpass(), 1); CHECK_EQ(vkn_rp_fxpass_acts(), 1);   // the default
    vkn_rp_depth_general_set(0); CHECK_EQ(vkn_rp_fxpass_acts(), 0); vkn_rp_depth_general_set(1);   // legacy depth layouts: no in-place read is legal, FXPASS does nothing
    make_pipes();
    const vkn_rp_stats d0 = run(0, 0), d1 = run(1, 1), d2 = run(2, 2);
    mk_ds_aspects = 0; const vkn_rp_stats db = run(3, 1); mk_ds_aspects = 1;
    g_seq = "NTMTTMNTSTPXTMT"; const vkn_rp_stats dl = run(4, 1); g_seq = "NTMTTMNTSTPZTMT";
    vkn_rp_fxpass_set(1);
    // the picture: the depth plane after every frame and what every reader saw (as a tile GPU shows it) equal in =0 / =1 / =2
    int diff = 0;
    for (int f = 0; f < FRAMES; f++) { CHECK(g_hash[0][f] != 0); if (g_hash[1][f] != g_hash[0][f] || g_hash[2][f] != g_hash[0][f]) diff++; }
    CHECK_EQ(diff, 0);
    for (int f = 1; f < FRAMES; f++) CHECK(g_hash[0][f] != g_hash[0][f - 1]);   // (the scenario changes the depth every frame)
    CHECK_EQ(g_njr[0], FRAMES * 11); CHECK_EQ(g_njr[1], g_njr[0]); CHECK_EQ(g_njr[2], g_njr[0]);   // 11 readers a frame (7 T, 3 M, P: the journal hashes the image's depth plane)
    int jd = 0; for (uint32_t i = 0; i < g_njr[0]; i++) if (g_jr[1][i] != g_jr[0][i] || g_jr[2][i] != g_jr[0][i]) jd++;
    CHECK_EQ(jd, 0);
    CHECK_EQ(g_split[0], 0); CHECK_EQ(g_split[1], 0); CHECK_EQ(g_split[2], 0);   // no read where a tile GPU and a sysmem GPU see other depth texels
    CHECK_EQ(g_verr[0], 0); CHECK_EQ(g_verr[1], 0); CHECK_EQ(g_verr[2], 0);         // per aspect: every mode is legal Vulkan
    // the passes: opaque 1 + transparent 11 (=0, =2) / 3 (=1) a frame
    CHECK_EQ(d0.begins, 12 * FRAMES); CHECK_EQ(d2.begins, d0.begins); CHECK_EQ(d1.begins, 4 * FRAMES);
    CHECK_EQ(d0.fx_end[VKN_RP_FX_RO_S][0], 4 * FRAMES); CHECK_EQ(d0.fx_end[VKN_RP_FX_Z_S][0], 4 * FRAMES); CHECK_EQ(d0.fx_end[VKN_RP_FX_RO_Z][0], FRAMES); CHECK_EQ(d0.fx_end[VKN_RP_FX_Z_Z][0], FRAMES);
    CHECK_EQ(d0.fx_end[VKN_RP_FX_S][0] + d0.fx_end[VKN_RP_FX_COL][0] + d0.fx_end[VKN_RP_FX_INPLACE][0] + d0.fx_end[VKN_RP_FX_RO_U][0], 0);
    for (int c = 0; c < VKN_RP_FX_N; c++) { CHECK_EQ(d2.fx_end[c][0], d0.fx_end[c][0]); CHECK_EQ(g_fx_run[0][c], (int)d0.fx_end[c][0]); CHECK_EQ(g_fx_run[1][c], (int)d1.fx_end[c][0]); }   // (vkn_rp_last_fx names each end)
    CHECK_EQ(d1.fx_end[VKN_RP_FX_S][0], FRAMES); CHECK_EQ(d1.fx_end[VKN_RP_FX_Z_Z][0], FRAMES);
    CHECK_EQ(d1.fx_end[VKN_RP_FX_RO_S][0] + d1.fx_end[VKN_RP_FX_Z_S][0] + d1.fx_end[VKN_RP_FX_RO_Z][0], 0);
    CHECK_EQ(d1.fx_kept_ro, 5 * FRAMES); CHECK_EQ(d1.fx_kept_fb, 6 * FRAMES); CHECK(d1.fx_kept_bytes > 0);
    CHECK_EQ(d2.fx_would_ro, 4 * FRAMES); CHECK_EQ(d2.fx_would_fb, 4 * FRAMES); CHECK(d2.fx_would_bytes > 0);   // (=2 counts at the ends 5.17 makes: 8 a frame)
    CHECK_EQ(d0.fx_kept_ro + d0.fx_kept_fb + d0.fx_would_ro + d0.fx_would_fb + d2.fx_kept_ro + d2.fx_kept_fb, 0);
    CHECK_EQ(d1.fx_rw[1], 3 * FRAMES); CHECK_EQ(d0.fx_rw[1], d1.fx_rw[1]); CHECK_EQ(d1.fx_rw[0] + d1.fx_rw[2], 0);   // the M draws
    uint64_t w1 = 0; for (int w = 0; w < VKN_RP_WHY_N; w++) w1 += d1.fx_why[w][0];
    CHECK_EQ(w1, d1.ends); CHECK_EQ(d1.fx_why[VKN_RP_WHY_BARRIER][0], 3 * FRAMES);   // the engine barrier + P + the T after Z
    CHECK((d1.model_load + d1.model_store) < (d0.model_load + d0.model_store));
    CHECK_EQ(d0.model_load + d0.model_store, d2.model_load + d2.model_store);
    CHECK_EQ(d1.ro_wr_left + d0.ro_wr_left, 0);
    // the controls: =1 under the one-bit validator names the subpasses that sample the depth and write the stencil (the gain rests on the
    // per-aspect rule); the liar - a depth writer that says "stencil only" - is named per aspect and splits the tile / sysmem views
    CHECK(g_verr[3] > 0); CHECK_EQ(db.begins, d1.begins);
    CHECK(g_verr[4] > 0); CHECK(g_split[4] > 0);
    { int ld = 0; for (uint32_t i = 0; i < g_njr[4] && i < g_njr[0]; i++) if (g_jr[4][i] != g_jr[0][i]) ld++;
      printf("controls: the one-bit validator names %d commands at =1; the liar: the validator names %d, %llu reads split between a tile and a sysmem GPU, %d journal entries differ\n",
             g_verr[3], g_verr[4], (unsigned long long)g_split[4], ld); }
    (void)dl;
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    vkn_mtf_fini();
    if (g_fails) { printf("vkn_fxpass_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("vkn_fxpass_test: %d checks passed\n", g_checks);
    return 0;
}
